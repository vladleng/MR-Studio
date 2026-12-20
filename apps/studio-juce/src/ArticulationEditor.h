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

inline juce::File articulationLibrary(const Desktop& owner){
    return juce::File(juce::String(owner.prefsFile.parent_path().wstring().c_str())).getChildFile("ArticulationMaps");
}
inline mrs::ArticulationMap loadArticulationFile(const juce::File& file){
    if(!file.existsAsFile()||file.getSize()>1024*1024)throw std::runtime_error("Missing or oversized articulation map");
    return mrs::read_articulations(file.loadFileAsString().toStdString());
}
inline juce::File storeArticulation(const juce::File& root,const mrs::ArticulationMap& map){
    if(root.createDirectory().failed())throw std::runtime_error("Cannot create ArticulationMaps");
    const auto data=mrs::serialize_articulations(map);
    auto stem=juce::File::createLegalFileName(juce::String(map.name)).substring(0,100).trim();
    if(stem.isEmpty())stem="Map";
    auto file=root.getChildFile(stem+".mrart");
    if(file.existsAsFile()&&file.getSize()<1024*1024&&file.loadFileAsString().toStdString()==data)return file;
    file=file.getNonexistentSibling();
    if(!file.replaceWithText(data))throw std::runtime_error("Cannot save articulation map");
    return file;
}
inline juce::String artText(const char* s){return juce::String::fromUTF8(s);}
class ArticulationEditor final : public juce::Component,private juce::ListBoxModel {
    using String=juce::String;
    juce::Component::SafePointer<Desktop> desktop;
    mrs::Id track,projectId;
    mrs::ArticulationMap map;
    int index{};
    juce::ComboBox type,channel;
    juce::ListBox rows;
    juce::TextEditor search;
    std::vector<int> filtered;
    bool syncing{};
    juce::TextButton librarySave{artText("Сохранить в библиотеку")};
    juce::TextButton patchUpdate{"Update"};
    juce::File libraryFile;
    std::optional<mrs::ArticulationMap> savedPatch;
    void bindPatch(juce::File file){
        libraryFile=file;
        savedPatch=map;
        patchUpdate.setTooltip(artText("Обновить патч на дорожке и в библиотеке\n")+file.getFullPathName());
    }
    void locatePatch(){
        libraryFile=juce::File{};savedPatch.reset();
        patchUpdate.setTooltip(artText("Обновить патч на дорожке без закрытия редактора"));
        if(!desktop)return;
        const auto files=articulationLibrary(*desktop).findChildFiles(juce::File::findFiles,false,"*.mrart");
        juce::File match;
        for(const auto& file:files){
            try{
                if(loadArticulationFile(file)!=map)continue;
                if(match!=juce::File{})return;
                match=file;
            }catch(const std::exception&){continue;}
        }
        if(match!=juce::File{})bindPatch(match);
    }
    int getNumRows() override{return static_cast<int>(filtered.size());}
    void paintListBoxItem(int i,juce::Graphics& g,int width,int h,bool selected) override{
        if(i<0||i>=getNumRows())return;
        const int n=filtered[static_cast<std::size_t>(i)];
        const auto& row=map.rows.at(static_cast<std::size_t>(n));
        g.fillAll(juce::Colour(selected?accent:i%2?surface:contentSurface).withAlpha(selected?.42f:1.f));
        g.setColour(juce::Colour(0xff000000u|row.rgb));g.fillRoundedRectangle(5.f,3.f,10.f,static_cast<float>(h-6),2.f);
        g.setFont(HomeDesign::projectPathFont(10.f));g.setColour(juce::Colour(primaryText));
        auto cell=[&](String text,int x,int w){g.drawText(text,x,0,w,h,juce::Justification::centredLeft);};
        cell(String(n+1),22,30);cell(String(row.name),54,174);
        cell(String(row.pitch)+"  "+PianoRoll::noteName(row.pitch),232,78);
        cell(row.channel<0?String("Track"):String(row.channel+1),315,50);
        cell(String(row.velocity),371,45);cell(row.momentary?"Momentary":"Latch",420,92);
        if(row.id==map.default_id)cell("Default",516,width-518);
    }
    void refreshList(){
        syncing=true;filtered.clear();
        const auto query=search.getText().trim();
        int selected=-1;
        for(int i=0;i<static_cast<int>(map.rows.size());++i){
            const auto& r=map.rows[static_cast<std::size_t>(i)];
            if(query.isNotEmpty()&&!String(r.name).containsIgnoreCase(query)&&!String(r.pitch).contains(query))continue;
            if(index==i)selected=getNumRows();
            filtered.push_back(i);
        }
        rows.updateContent();
        if(selected>=0)rows.selectRow(selected);else rows.deselectAllRows();
        rows.repaint();syncing=false;
    }
    void selectedRowsChanged(int i) override{
        if(syncing||i<0||i>=getNumRows())return;
        const int next=filtered[static_cast<std::size_t>(i)];
        if(next==index)return;
        attempt([&]{commitRow();index=next;showRow();});
    }
    juce::TextEditor title,name,pitch,velocity,color,lead,pulse,report;
    juce::Label note;
    juce::ToggleButton initial{"Default"};
    juce::TextButton swatch,add{"+ Add"},remove{"Remove"},save{"Save map..."},load{"Open map..."},
        importButton{juce::String::fromUTF8("Импорт Sound Variations...")},apply{"Apply"},clear{"Unassign"};
    std::unique_ptr<juce::FileChooser> chooser;
    static String hex(std::uint32_t value){return String::toHexString(static_cast<int>(value)).paddedLeft('0',6).toUpperCase();}
    void showRow(){
        const auto& row=map.rows.at(static_cast<std::size_t>(index));
        refreshList();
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
        try{fn();}catch(const std::exception& e){report.setText(String::fromUTF8(e.what()));refreshList();}
    }
    void append(){
        mrs::Articulation row;
        row.id=mrs::new_id().value;row.name="Articulation "+std::to_string(map.rows.size()+1);
        search.clear();index=static_cast<int>(map.rows.size());map.rows.push_back(row);showRow();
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
                    safe->locatePatch();safe->search.clear();safe->index=0;safe->showRow();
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
        rows.setComponentID("art-map-table");rows.setModel(this);rows.setRowHeight(23);rows.setColour(juce::ListBox::backgroundColourId,juce::Colour(contentSurface));
        addAndMakeVisible(rows);addAndMakeVisible(search);addAndMakeVisible(librarySave);
        search.setTextToShowWhenEmpty(artText("Поиск по имени или MIDI"),juce::Colour(secondaryText));
        search.onTextChange=[this]{refreshList();};
        addAndMakeVisible(patchUpdate);patchUpdate.setComponentID("art-map-update");
        velocity.setComponentID("art-map-velocity");
        patchUpdate.onClick=[this]{attempt([&]{
            if(!desktop||desktop->project()->id!=projectId)throw std::runtime_error("Project changed. Reopen this editor.");
            commitRow();refreshList();
            if(savedPatch&&loadArticulationFile(libraryFile)!=*savedPatch)
                throw std::runtime_error("Patch changed on disk. Reopen it or save a copy.");
            desktop->app.set_articulation_map(track,map);
            desktop->refresh(true);
            if(savedPatch){
                if(!libraryFile.replaceWithText(mrs::serialize_articulations(map)))
                    throw std::runtime_error("Track updated. Cannot update library file.");
                savedPatch=map;
                report.setText(artText("Патч обновлён на дорожке и в библиотеке\n")+libraryFile.getFullPathName());
            }else report.setText(artText("Патч обновлён на дорожке. Для повторного использования сохраните его в библиотеку."));
        });};
        librarySave.onClick=[this]{attempt([&]{
            if(!desktop)return;
            commitRow();refreshList();
            const auto saved=storeArticulation(articulationLibrary(*desktop),map);
            bindPatch(saved);
            report.setText(artText("Сохранено в библиотеку\n")+saved.getFullPathName());
        });};
        for(auto* box:{&type,&channel})addAndMakeVisible(*box);
        addAndMakeVisible(initial);
        initial.setTooltip(juce::String::fromUTF8("Latch при запуске до первого события"));
        type.onChange=[this]{initial.setEnabled(type.getSelectedId()==1);if(!initial.isEnabled())initial.setToggleState(false,juce::dontSendNotification);};
        report.setMultiLine(true);report.setReadOnly(true);report.setScrollbarsShown(true);
        type.addItem("Latch",1);type.addItem("Momentary",2);channel.addItem("Track",1);
        for(int i=1;i<=16;++i)channel.addItem(String(i),i+1);
        save.setButtonText(artText("Экспорт..."));load.setButtonText(artText("Открыть..."));
        apply.setButtonText(artText("Назначить карту"));clear.setButtonText(artText("Отвязать"));
        report.setText(artText("Сохраните карту в библиотеку для быстрого выбора на других дорожках."));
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
        locatePatch();setSize(934,684);
    }
    ~ArticulationEditor() override{rows.setModel(nullptr);}
    void paint(juce::Graphics& g) override{
        g.fillAll(juce::Colour(studioDialogBackground));drawStudioDialogSection(g,{624,90,298,306});
        g.setColour(juce::Colour(secondaryText));g.setFont(HomeDesign::projectPathFont(10.f));
        auto caption=[&](String text,int x,int y,int w){g.drawText(text,x,y,w,20,juce::Justification::centredLeft);};
        caption(artText("Карта / патч"),14,6,300);caption(artText("Опережение, мс"),638,6,136);caption(artText("Импульс, мс"),786,6,130);
        caption("#",36,90,30);caption(artText("Артикуляция"),68,90,164);caption("MIDI",246,90,72);
        caption(artText("Канал"),329,90,52);caption("Vel.",385,90,42);caption(artText("Тип"),434,90,78);
        caption(artText("Имя"),638,103,244);caption(artText("MIDI 0–127"),638,162,112);caption(artText("Канал"),786,162,120);
        caption(artText("Velocity 1–127"),638,221,125);caption("RGB",786,221,120);caption(artText("Тип"),638,280,130);
        caption(artText("Активная строка"),638,357,134);caption(String(index+1)+" / "+String(static_cast<int>(map.rows.size())),786,357,120);
    }
    void paintOverChildren(juce::Graphics& g) override{
        g.setColour(swatch.findColour(juce::TextButton::buttonColourId));
        g.fillRoundedRectangle(swatch.getBounds().reduced(4).toFloat(),3.f);
    }
    void resized() override{
        title.setBounds(14,27,304,27);search.setBounds(328,27,282,27);
        lead.setBounds(638,27,132,27);pulse.setBounds(786,27,122,27);
        importButton.setBounds(14,60,220,26);load.setBounds(242,60,112,26);save.setBounds(362,60,112,26);
        add.setBounds(482,60,60,26);remove.setBounds(546,60,64,26);
        rows.setBounds(14,112,596,552);
        name.setBounds(638,124,270,28);pitch.setBounds(638,183,70,28);note.setBounds(710,183,60,28);
        channel.setBounds(786,183,122,28);velocity.setBounds(638,242,132,28);
        color.setBounds(786,242,86,28);swatch.setBounds(880,242,28,28);
        type.setBounds(638,301,132,28);initial.setBounds(786,301,122,28);
        report.setBounds(624,406,298,174);librarySave.setBounds(624,590,185,30);patchUpdate.setBounds(817,590,105,30);
        clear.setBounds(624,631,105,33);apply.setBounds(737,631,185,33);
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

// Shared quick picker for the channel inspector and the Piano Roll.
class ArticulationPicker final:public juce::TextButton {
    Desktop& owner;
    std::optional<mrs::Id> target;
    std::unique_ptr<juce::FileChooser> chooser;
    void assign(const juce::File& file,bool remember){
        if(!target)return;
        owner.run([&]{
            auto map=loadArticulationFile(file);
            if(remember)storeArticulation(articulationLibrary(owner),map);
            owner.app.set_articulation_map(*target,std::move(map));
        });
    }
    void menu(){
        if(!target)return;
        const auto library=articulationLibrary(owner);
        auto files=library.findChildFiles(juce::File::findFiles,false,"*.mrart");
        files.sort();
        juce::PopupMenu popup;popup.setLookAndFeel(&owner.theme);
        popup.addSectionHeader(artText("Карты артикуляций"));
        popup.addItem(1,artText("Редактор и импорт..."));
        popup.addItem(2,artText("Добавить из .mrart..."));
        popup.addItem(3,artText("Без карты"));
        popup.addSeparator();popup.addSectionHeader(artText("Библиотека"));
        if(files.isEmpty())popup.addItem(4,artText("Нет сохранённых карт"),false);
        for(int i=0;i<files.size();++i)popup.addItem(i+10,files[i].getFileNameWithoutExtension());
        auto safe=juce::Component::SafePointer<ArticulationPicker>(this);
        popup.showMenuAsync(studioPopupOptions(this),[safe,files,id=*target,store=owner.app.services().projects](int result){
            if(!safe||!result||safe->target!=id||safe->owner.app.services().projects!=store)return;
            if(result==1)openArticulationEditor(safe->owner,id);
            else if(result==2){
                safe->chooser=std::make_unique<juce::FileChooser>("Articulation map",juce::File{},"*.mrart");
                safe->chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
                    [safe,id,store](const juce::FileChooser& fc){
                        if(safe&&safe->target==id&&safe->owner.app.services().projects==store&&fc.getResult().existsAsFile())
                            safe->assign(fc.getResult(),true);
                    });
            }else if(result==3)safe->owner.run([&]{safe->owner.app.set_articulation_map(id,{});});
            else if(result>=10&&result-10<files.size())safe->assign(files[result-10],false);
        });
    }
public:
    explicit ArticulationPicker(Desktop& d):owner(d){
        onClick=[this]{menu();};
        setTooltip(artText("Выбрать карту из библиотеки или открыть редактор"));
    }
    void bind(const mrs::Track* track){
        target=track?std::optional{track->id}:std::nullopt;
        setButtonText((track&&track->articulations?juce::String(track->articulations->name):artText("Артикуляции"))+artText(" ▾"));
    }
};
}
