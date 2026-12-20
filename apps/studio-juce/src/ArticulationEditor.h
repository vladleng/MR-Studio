#pragma once
#include "PianoRoll.h"

namespace ui {
struct VariationPreview {
    mrs::ArticulationMap map;
    juce::String report;
};

inline int articulationNumber(const juce::String& text,int low,int high){
    if(text.isEmpty()||text.length()>6||!text.containsOnly("0123456789")||
       text.getIntValue()<low||text.getIntValue()>high)
        throw std::invalid_argument("Check numeric fields and ranges");
    return text.getIntValue();
}
inline VariationPreview importVariations(const juce::String& xml){
    using juce::String;
    if(xml.containsIgnoreCase("<!DOCTYPE")||xml.length()>1024*1024)
        throw std::invalid_argument("Unsupported XML");
    auto root=juce::XmlDocument::parse(xml);
    if(!root||!root->hasTagName("Music.KeySwitchList"))throw std::invalid_argument("Expected Music.KeySwitchList");
    VariationPreview result;
    auto& map=result.map;
    map.name=root->getStringAttribute("name","Sound Variations").toStdString();
    for(auto* item:root->getChildIterator()){
        if(item->getStringAttribute("x:id")=="score"){
            map.default_id=item->getStringAttribute("defaultVariation").toStdString();
            continue;
        }
        const auto cmd=item->getStringAttribute("activation").trim();
        const auto title=item->getStringAttribute("name",item->getTagName());
        bool simple=item->hasTagName("Attributes")&&cmd.startsWith("note")&&!item->getFirstChildElement();
        for(int i=0;i<item->getNumAttributes();++i){
            const auto key=item->getAttributeName(i);
            if(key!="name"&&key!="id"&&key!="color"&&key!="activation"&&key!="pitch"&&
               key!="momentary"&&key!="velocity"&&key!="channel")simple=false;
        }
        mrs::Articulation row;
        row.id=item->getStringAttribute("id").toStdString();
        row.name=title.toStdString();
        String detail;
        try{
            if(!simple||row.id.empty()||row.name.empty())throw std::invalid_argument("Unsupported command");
            row.pitch=articulationNumber(cmd.substring(4),0,127);
            row.momentary=articulationNumber(item->getStringAttribute("momentary","0"),0,1)!=0;
            if(item->hasAttribute("velocity"))row.velocity=articulationNumber(item->getStringAttribute("velocity"),1,127);
            else detail+="  Velocity 100*";
            if(item->hasAttribute("channel"))row.channel=articulationNumber(item->getStringAttribute("channel"),1,16)-1;
            else detail+="  Track*";
            const auto color=item->getStringAttribute("color");
            if((color.length()==8||color.length()==6)&&color.containsOnly("0123456789abcdefABCDEF"))
                row.rgb=static_cast<std::uint32_t>(color.getHexValue64()&0xffffff);
            else detail+="  Color*";
        }catch(const std::invalid_argument&){
            result.report+=juce::String::fromUTF8("Skipped / пропущено: ")+title+"  "+cmd+"  "+item->toString().substring(0,240)+"\n";
            continue;
        }
        result.report+=title+"  MIDI "+String(row.pitch)+(row.momentary?"  Momentary":"  Latch")+detail+"\n";
        map.rows.push_back(std::move(row));
    }
    if(!map.default_id.empty()&&std::ranges::find(map.rows,map.default_id,&mrs::Articulation::id)==map.rows.end()){
        result.report+="Default variation unavailable\n";map.default_id.clear();
    }
    result.report="Imported: "+String(static_cast<int>(map.rows.size()))+juce::String::fromUTF8("   * Подставлено MR Studio\n")+result.report;
    if(!map.rows.empty())map.validate();
    return result;
}

class ArticulationEditor final : public juce::Component {
    using String=juce::String;
    juce::Component::SafePointer<Desktop> desktop;
    mrs::Id track,projectId;
    mrs::ArticulationMap map;
    int index{};
    juce::ComboBox rows,type,channel;
    juce::TextEditor title,name,pitch,velocity,color,lead,pulse,report;
    juce::Label note;
    juce::ToggleButton initial{"Default"};
    juce::TextButton swatch,add{"+ Add"},remove{"Remove"},save{"Save map..."},load{"Open map..."},
        importButton{juce::String::fromUTF8("Импорт Sound Variations...")},apply{"Apply"},clear{"Unassign"};
    std::unique_ptr<juce::FileChooser> chooser;
    static String hex(std::uint32_t value){return String::toHexString(static_cast<int>(value)).paddedLeft('0',6).toUpperCase();}
    void showRow(){
        const auto& row=map.rows.at(static_cast<std::size_t>(index));
        rows.clear(juce::dontSendNotification);
        int i=0;
        for(const auto& r:map.rows)rows.addItem((map.default_id==r.id?String("* "):String{})+String(r.name)+juce::String::fromUTF8("   ·   ")+String(r.pitch),++i);
        rows.setSelectedId(index+1,juce::dontSendNotification);
        title.setText(map.name,false);lead.setText(String(map.lead_ms),false);pulse.setText(String(map.pulse_ms),false);
        name.setText(row.name,false);pitch.setText(String(row.pitch),false);pitch.onTextChange();velocity.setText(String(row.velocity),false);
        channel.setSelectedId(row.channel+2,juce::dontSendNotification);
        type.setSelectedId(row.momentary?2:1,juce::dontSendNotification);
        initial.setEnabled(!row.momentary);
        color.setText(hex(row.rgb),false);color.onTextChange();initial.setToggleState(map.default_id==row.id,juce::dontSendNotification);
        remove.setEnabled(map.rows.size()>1);repaint();
    }
    void commitRow(){
        auto candidate=map;
        auto& row=candidate.rows.at(static_cast<std::size_t>(index));
        candidate.name=title.getText().trim().toStdString();
        row.name=name.getText().trim().toStdString();
        row.pitch=articulationNumber(pitch.getText(),0,127);
        row.velocity=articulationNumber(velocity.getText(),1,127);
        row.channel=channel.getSelectedId()-2;
        row.momentary=type.getSelectedId()==2;
        if(color.getText().length()!=6)throw std::invalid_argument("Use six RGB digits");
        row.rgb=static_cast<std::uint32_t>(color.getText().getHexValue32());
        candidate.lead_ms=articulationNumber(lead.getText(),0,500);
        candidate.pulse_ms=articulationNumber(pulse.getText(),1,2000);
        if(initial.getToggleState()&&!row.momentary)candidate.default_id=row.id;
        else if(candidate.default_id==row.id)candidate.default_id.clear();
        candidate.validate();map=std::move(candidate);
    }
    template<class F> void attempt(F fn){
        try{fn();}catch(const std::exception& e){report.setText(String::fromUTF8(e.what()));rows.setSelectedId(index+1,juce::dontSendNotification);}
    }
    void append(){
        mrs::Articulation row;
        row.id=mrs::new_id().value;row.name="Articulation "+std::to_string(map.rows.size()+1);
        index=static_cast<int>(map.rows.size());map.rows.push_back(row);showRow();
    }
    void choose(bool writing,bool xml){
        if(writing)commitRow();
        chooser=std::make_unique<juce::FileChooser>(xml?"Sound Variations":"Articulation map",juce::File{},xml?"*.keyswitch":"*.mrart");
        using B=juce::FileBrowserComponent;
        chooser->launchAsync(B::canSelectFiles|(writing?B::saveMode|B::warnAboutOverwriting:B::openMode),
            [safe=juce::Component::SafePointer<ArticulationEditor>(this),writing,xml](const auto& fc){
                if(!safe||fc.getResult()==juce::File{})return;
                safe->attempt([&]{
                    auto file=fc.getResult();
                    if(writing){
                        safe->commitRow();
                        if(!file.hasFileExtension("mrart")){
                            file=file.withFileExtension("mrart");
                            if(file.existsAsFile())throw std::runtime_error("Select the existing .mrart file to overwrite it");
                        }
                        if(!file.replaceWithText(mrs::serialize_articulations(safe->map)))throw std::runtime_error("Cannot save map");
                        safe->report.setText("Saved "+file.getFileName());return;
                    }
                    if(file.getSize()>1024*1024)throw std::invalid_argument("Map exceeds 1 MiB");
                    const auto text=file.loadFileAsString();
                    if(xml){
                        auto preview=importVariations(text);safe->report.setText(preview.report);
                        safe->report.moveCaretToTop(false);
                        if(preview.map.rows.empty())return;
                        safe->map=std::move(preview.map);
                    }else{safe->map=mrs::read_articulations(text.toStdString());safe->report.setText(file.getFileName());}
                    safe->index=0;safe->showRow();
                });
            });
    }
public:
    ArticulationEditor(Desktop& d,const mrs::Track& t):desktop(&d),track(t.id),projectId(d.project()->id){
        configureStudioDialogPanel(*this);configureStudioDialogPrimary(apply);
        for(auto* b:{&add,&remove,&save,&load,&importButton,&apply,&clear})addAndMakeVisible(*b);
        for(auto* e:{&title,&name,&pitch,&velocity,&color,&lead,&pulse,&report})addAndMakeVisible(*e);
        for(auto* e:{&pitch,&velocity,&lead,&pulse})e->setInputRestrictions(4,"0123456789");
        addAndMakeVisible(swatch);swatch.setTooltip(juce::String::fromUTF8("Выбрать цвет артикуляции"));
        color.setInputRestrictions(6,"0123456789abcdefABCDEF");
        color.onTextChange=[this]{
            swatch.setColour(juce::TextButton::buttonColourId,juce::Colour(0xff000000u|static_cast<unsigned>(color.getText().getHexValue32())));
            repaint(swatch.getBounds());
        };
        swatch.onClick=[this]{
            if(!desktop)return;
            auto chosen=std::make_shared<std::uint32_t>(color.getText().getHexValue32());
            juce::PopupMenu popup;
            auto palette=std::make_unique<MenuColourPalette>(desktop->theme,*chosen,chosen,true,true);
            palette->setName("Articulation colors");
            popup.addCustomItem(1,std::move(palette),nullptr,"Articulation colors");
            popup.showMenuAsync(studioPopupOptions(&swatch),[safe=juce::Component::SafePointer<ArticulationEditor>(this),chosen](int result){
                if(safe&&result==1)safe->color.setText(hex(*chosen));
            });
        };
        pitch.onTextChange=[this]{note.setText(PianoRoll::noteName(std::clamp(pitch.getText().getIntValue(),0,127)),juce::dontSendNotification);};
        configureStudioDialogLabel(note);addAndMakeVisible(note);
        for(auto* box:{&rows,&type,&channel})addAndMakeVisible(*box);
        addAndMakeVisible(initial);
        initial.setTooltip(juce::String::fromUTF8("Latch при запуске до первого события"));
        type.onChange=[this]{initial.setEnabled(type.getSelectedId()==1);if(!initial.isEnabled())initial.setToggleState(false,juce::dontSendNotification);};
        report.setMultiLine(true);report.setReadOnly(true);report.setScrollbarsShown(true);
        report.setText(juce::String::fromUTF8("Apply — назначить карту дорожке. Save map — сохранить отдельный пресет."));
        type.addItem("Latch",1);type.addItem("Momentary",2);channel.addItem("Track",1);
        for(int i=1;i<=16;++i)channel.addItem(String(i),i+1);
        rows.onChange=[this]{attempt([&]{commitRow();index=rows.getSelectedId()-1;showRow();});};
        add.onClick=[this]{attempt([&]{commitRow();if(map.rows.size()<512)append();});};
        remove.onClick=[this]{attempt([&]{commitRow();if(map.rows.at(index).id==map.default_id)map.default_id.clear();
            map.rows.erase(map.rows.begin()+index);index=0;showRow();});};
        load.onClick=[this]{choose(false,false);};importButton.onClick=[this]{choose(false,true);};
        save.onClick=[this]{attempt([&]{choose(true,false);});};
        auto assign=[this](bool reset){attempt([&]{
            if(!desktop)return;
            if(desktop->project()->id!=projectId)throw std::runtime_error("Project changed. Reopen this editor.");
            if(!reset)commitRow();
            desktop->app.set_articulation_map(track,reset?std::nullopt:std::optional{map});
            desktop->refresh(true);
            if(auto* w=findParentComponentOfClass<juce::DialogWindow>())w->exitModalState(0);
        });};
        apply.onClick=[assign]{assign(false);};clear.onClick=[assign]{assign(true);};
        if(t.articulations){map=*t.articulations;showRow();}else{map.name=t.name;append();}
        setSize(626,442);
    }
    void paint(juce::Graphics& g) override{
        g.fillAll(juce::Colour(studioDialogBackground));drawStudioDialogSection(g,{10,94,606,127});
        g.setColour(juce::Colour(secondaryText));g.setFont(HomeDesign::projectPathFont(10.f));
        auto caption=[&](String text,int x,int y,int w){g.drawText(text,x,y,w,20,juce::Justification::centredLeft);};
        caption(juce::String::fromUTF8("Карта / патч"),18,6,290);caption(juce::String::fromUTF8("Lead 0–500 ms"),336,6,128);caption(juce::String::fromUTF8("Latch 1–2000 ms"),474,6,135);
        caption(juce::String::fromUTF8("Имя"),18,99,270);caption("RGB",324,99,96);caption(juce::String::fromUTF8("Тип"),446,99,140);
        caption(juce::String::fromUTF8("MIDI 0–127"),18,157,120);caption(juce::String::fromUTF8("Канал"),172,157,115);caption(juce::String::fromUTF8("Velocity 1–127"),324,157,120);
    }
    void paintOverChildren(juce::Graphics& g) override{
        g.setColour(swatch.findColour(juce::TextButton::buttonColourId));
        g.fillRoundedRectangle(swatch.getBounds().reduced(4).toFloat(),3.f);
    }
    void resized() override{
        title.setBounds(18,27,304,26);lead.setBounds(336,27,124,26);pulse.setBounds(474,27,134,26);
        rows.setBounds(18,61,408,26);add.setBounds(434,61,78,26);remove.setBounds(520,61,88,26);
        name.setBounds(18,120,292,28);color.setBounds(324,120,80,28);swatch.setBounds(408,120,28,28);type.setBounds(446,120,162,28);
        pitch.setBounds(18,178,78,28);note.setBounds(98,178,70,28);channel.setBounds(172,178,138,28);
        velocity.setBounds(324,178,110,28);initial.setBounds(446,178,140,28);
        importButton.setBounds(18,231,236,28);load.setBounds(262,231,162,28);save.setBounds(432,231,176,28);
        report.setBounds(18,268,590,121);clear.setBounds(18,398,128,30);apply.setBounds(458,398,150,30);
    }
};
inline juce::DialogWindow* openArticulationEditor(Desktop& desktop,const mrs::Id& id){
    auto p=desktop.project();
    auto t=std::ranges::find(p->tracks,id,&mrs::Track::id);
    if(t==p->tracks.end()||t->kind!=mrs::TrackKind::instrument||desktop.standaloneLive)return nullptr;
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle=juce::String::fromUTF8("Артикуляции · ")+juce::String(t->name);
    options.dialogBackgroundColour=juce::Colour(studioDialogBackground);
    options.content.setOwned(new ArticulationEditor(desktop,*t));
    options.componentToCentreAround=&desktop;options.resizable=false;options.useNativeTitleBar=true;
    auto* window=options.launchAsync();
    window->setLookAndFeel(&desktop.theme);
    return window;
}
}
