#pragma once
#include "Controls.h"
#include "GrooveArticulation.h"
#include <future>
#include <chrono>

namespace ui {
class GrooveBrowser final:public juce::Component,private juce::ListBoxModel,private juce::Timer {
public:
    using Choose=std::function<void(bool,std::function<void(const juce::File&)>)>;
    struct Target {std::shared_ptr<const mrs::Project> project;std::optional<mrs::Id> track;bool operator==(const Target&) const=default;};
    using GetTarget=std::function<Target()>;
    using PreviewStart=std::function<bool(const mrs::Id&,mrs::MidiClip,const std::optional<mrs::ArticulationMap>&)>;
    using PreviewStop=std::function<void()>;
    using PreviewState=std::function<bool()>;
    GrooveBrowser(juce::File rootPath,Choose choosePath,GetTarget getTarget,PreviewStart start,PreviewStop stop,PreviewState state):root(std::move(rootPath)),choose(std::move(choosePath)),target(std::move(getTarget)),previewStart(std::move(start)),previewStop(std::move(stop)),previewState(std::move(state)){
        for(auto* c:{static_cast<juce::Component*>(&importFile),static_cast<juce::Component*>(&importFolder),static_cast<juce::Component*>(&cancelButton),static_cast<juce::Component*>(&search),static_cast<juce::Component*>(&folders),static_cast<juce::Component*>(&tuning),static_cast<juce::Component*>(&sourceProfiles),static_cast<juce::Component*>(&list),static_cast<juce::Component*>(&status),static_cast<juce::Component*>(&targetLabel),static_cast<juce::Component*>(&targetMaps),static_cast<juce::Component*>(&mapping),static_cast<juce::Component*>(&playButton)})addAndMakeVisible(c);
        setTitle("Grooves library");importFile.setTitle("Import Ample Sound BRiff file");importFolder.setTitle("Import Ample Sound BRiff folder");search.setTitle("Search grooves");search.setTextToShowWhenEmpty("Search grooves",juce::Colour(secondaryText));tuning.setTitle("Original instrument tuning: string ID=MIDI pitch");tuning.setTextToShowWhenEmpty("Legacy source tuning: ID=MIDI",juce::Colour(secondaryText));tuning.setTooltip("For legacy BRiff only: specify the actual open-string pitches of the source instrument. Leave empty to preserve unresolved notes.");sourceProfiles.setTitle("Source tuning profile for legacy BRiff");sourceProfiles.addItem("Source tuning: not assigned",1);sourceProfiles.addItem("Standard bass 4 strings (EADG)",2);sourceProfiles.addItem("Standard bass 5 strings (BEADG)",3);sourceProfiles.addItem("Custom string pitches",4);sourceProfiles.setSelectedId(1,juce::dontSendNotification);sourceProfiles.onChange=[this]{int choice=sourceProfiles.getSelectedId();if(choice==1)tuning.setText("",false);else if(choice==2)tuning.setText("1=43,2=38,3=33,4=28",false);else if(choice==3)tuning.setText("1=43,2=38,3=33,4=28,5=23",false);else tuning.grabKeyboardFocus();};tuning.onTextChange=[this]{sourceProfiles.setSelectedId(4,juce::dontSendNotification);};
        targetMaps.setTitle("Target instrument articulation map");mapping.setTitle("Match source articulations to target keyswitches");mapping.onClick=[this]{openMapping();};playButton.setTitle("Preview groove through selected track at project tempo");playButton.onClick=[this]{togglePreview();};targetMaps.onChange=[this]{loadMapChoice();};targetLabel.setFont(Theme::browserFont());targetLabel.setJustificationType(juce::Justification::centredLeft);reloadTargetMaps();
        search.setFont(Theme::browserFont());tuning.setFont(Theme::browserFont());status.setFont(Theme::browserFont());status.setJustificationType(juce::Justification::centredLeft);list.setRowHeight(58);list.setColour(juce::ListBox::backgroundColourId,juce::Colour(contentSurface));
        importFile.onClick=[this]{chooseSource(false);};importFolder.onClick=[this]{chooseSource(true);};cancelButton.onClick=[this]{cancel->store(true);cancelButton.setEnabled(false);};search.onTextChange=[this]{filter();};folders.onChange=[this]{filter();};
        folders.addItem("All folders",1);folders.setSelectedId(1,juce::dontSendNotification);mapping.setEnabled(false);playButton.setEnabled(false);setBusy(true);auto cancelState=cancel;auto library=root;work=std::async(std::launch::async,[library,cancelState]{return groove_riff::loadLibrary(library,*cancelState);});startTimerHz(12);
    }
    ~GrooveBrowser() override{stopPreview();stopTimer();cancel->store(true);list.setModel(nullptr);if(work.valid())work.wait();}
    const groove_riff::LibraryEntry* selected() const{const auto i=list.getSelectedRow();return i>=0&&i<static_cast<int>(visible.size())?&entries[visible[static_cast<std::size_t>(i)]]:nullptr;}
    void resized() override{
        auto area=getLocalBounds().reduced(4);
        auto actionRow=area.removeFromTop(26);
        auto controls=actionRow.removeFromLeft(std::min(300,actionRow.getWidth()));
        const auto third=controls.getWidth()/3;
        importFile.setBounds(controls.removeFromLeft(third).reduced(1));importFolder.setBounds(controls.removeFromLeft(third).reduced(1));cancelButton.setBounds(controls.reduced(1));
        auto filterRow=area.removeFromTop(26);
        folders.setBounds(filterRow.removeFromLeft(std::min(150,filterRow.getWidth()/2)).reduced(1));
        search.setBounds(filterRow.reduced(1));
        auto sourceRow=area.removeFromTop(26);
        if(sourceRow.getWidth()>=384){
            sourceProfiles.setBounds(sourceRow.removeFromLeft(std::min(232,sourceRow.getWidth()/2)).reduced(1));
            tuning.setBounds(sourceRow.removeFromLeft(std::min(220,sourceRow.getWidth())).reduced(1));
        }else{
            sourceProfiles.setBounds(sourceRow.removeFromLeft(std::min(232,sourceRow.getWidth())).reduced(1));
            auto tuningRow=area.removeFromTop(26);
            tuning.setBounds(tuningRow.removeFromLeft(std::min(220,tuningRow.getWidth())).reduced(1));
        }
        auto mapRow=area.removeFromTop(26);
        if(mapRow.getWidth()>=500){
            targetLabel.setBounds(mapRow.removeFromLeft(std::min(220,mapRow.getWidth()-305)).reduced(1));
        }else{
            targetLabel.setBounds(mapRow.removeFromLeft(std::min(220,mapRow.getWidth())).reduced(1));
            mapRow=area.removeFromTop(26);
        }
        auto mapControls=mapRow.removeFromLeft(std::min(305,mapRow.getWidth()));
        playButton.setBounds(mapControls.removeFromRight(45).reduced(1));mapping.setBounds(mapControls.removeFromRight(50).reduced(1));targetMaps.setBounds(mapControls.reduced(1));
        status.setBounds(area.removeFromBottom(28).reduced(2));list.setBounds(area.reduced(1));
    }
    void visibilityChanged() override{if(isShowing()){reloadTargetMaps();refreshTarget();}else stopPreview();}
    std::optional<mrs::ArticulationMap> selectedMap() const{if(savedMap)return savedMap;if(const auto* t=targetTrack())return t->articulations;return {};}
    groove_riff::Overrides overridesFor(const mrs::ArticulationMap& map) const{return groove_riff::readOverrides(root.getSiblingFile("GrooveMappings"),map);}
    const mrs::Track* targetTrack() const {if(!current.project||!current.track)return nullptr;const auto found=std::ranges::find(current.project->tracks,*current.track,&mrs::Track::id);return found!=current.project->tracks.end()&&found->kind==mrs::TrackKind::instrument?&*found:nullptr;}
    void selectedRowsChanged(int) override {stopPreview();mapping.setEnabled(selected()!=nullptr&&selectedMap().has_value());playButton.setEnabled(selected()!=nullptr&&targetTrack()!=nullptr);}
    void stopPreview(){if(previewActive&&previewStop)previewStop();previewActive=false;playButton.setButtonText("Play");}
    bool hasDrag() const{return draggedRiff.has_value();}
    mrs::Tick dragLength() const{return draggedRiff?draggedRiff->length:0;}
    void clearDrag(){draggedRiff.reset();draggedMap.reset();}
    void dropFeedback(const juce::String& text){status.setText(text,juce::dontSendNotification);status.setTooltip(text);}
    bool dragMapMatches(const mrs::Track& track) const{return !draggedMap||!track.articulations||draggedMap==track.articulations;}
    struct Drop {std::string name;mrs::MidiClip midi;std::optional<mrs::ArticulationMap> map;};
    Drop takeDrag(const mrs::Track& track){
        stopPreview();groove_riff::require(draggedRiff.has_value(),"No Groove drag source");auto riff=std::move(*draggedRiff);
        const auto map=draggedMap?draggedMap:track.articulations;clearDrag();
        groove_riff::require(!track.articulations||map==track.articulations,"Destination track has a different articulation map; choose its map or assign the selected one first");
        auto prepared=prepareFor(riff,track,map);if(!prepared.playable())throw std::runtime_error(prepared.blockers.front());
        return {std::move(riff.name),std::move(prepared.midi),map};
    }
    juce::var getDragSourceDescription(const juce::SparseSet<int>& rows) override {if(rows.size()!=1)return {};const int index=rows[0];if(index<0||index>=getNumRows())return {};stopPreview();draggedRiff=entries[visible[static_cast<std::size_t>(index)]].riff;draggedMap=savedMap;dropFeedback("Drag onto an instrument track");return juce::var("mrs-groove-riff");}
    bool mayDragToExternalWindows() const override{return false;} // private internal riff payload, not a file drag
    int getNumRows() override{return static_cast<int>(visible.size());}
    void paintListBoxItem(int index,juce::Graphics& g,int width,int height,bool selectedRow) override{
        if(index<0||index>=getNumRows())return;const auto& entry=entries[visible[static_cast<std::size_t>(index)]];const auto& riff=entry.riff;
        g.fillAll(juce::Colour(selectedRow?accent:index%2?surface:contentSurface).withAlpha(selectedRow?.40f:1.f));
        auto titleArea=juce::Rectangle<int>{6,1,std::max(1,width-12),16};
        if(!riff.warnings.empty()){
            g.setColour(juce::Colour(secondaryText));g.setFont(Theme::browserFont().boldened());
            g.drawText("!",titleArea.removeFromRight(12),juce::Justification::centred,false);
        }
        g.setColour(juce::Colour(primaryText));g.setFont(Theme::browserFont());
        g.drawFittedText(rowTitle(riff),titleArea,juce::Justification::centredLeft,1);
        paintPreview(g,riff,rowPreviewBounds(width,height));
    }
    static juce::String rowTitle(const groove_riff::Riff& riff){
        auto title=groove_riff::string(riff.name)+" | "+juce::String(riff.numerator)+"/"+juce::String(riff.denominator)+" | "+juce::String(static_cast<double>(riff.length)/mrs::ppq,1)+" beats";
        if(riff.tempo)title+=" | "+juce::String(*riff.tempo,1)+" BPM";
        if(!riff.key.empty())title+=" | "+groove_riff::string(riff.key);
        return title;
    }
    static juce::Rectangle<float> rowPreviewBounds(int width,int height){return {6.f,18.f,static_cast<float>(std::max(1,width-12)),static_cast<float>(std::max(1,height-21))};}
    static void paintPreview(juce::Graphics& g,const groove_riff::Riff& riff,juce::Rectangle<float> area){
        if(riff.length<=0||area.isEmpty())return;g.setColour(juce::Colour(panel));g.fillRoundedRectangle(area,2.f);area=area.reduced(2.f);if(area.isEmpty())return;
        // Real timing and pitch contour, not the one-row Groove template view.
        int low=127,high=0;bool effects{};for(const auto& e:riff.events){if(e.pitch){low=std::min(low,*e.pitch);high=std::max(high,*e.pitch);}else effects=true;}if(high<low){low=0;high=0;}const float effectBand=effects?4.f:0.f;const float pitchedHeight=std::max(1.f,area.getHeight()-effectBand);const float range=static_cast<float>(std::max(4,high-low+1));const float height=std::clamp(pitchedHeight/range,1.4f,5.f);const float scale=area.getWidth()/static_cast<float>(riff.length);
        const auto beatCount=riff.length/mrs::ppq;g.setColour(juce::Colour(secondaryText).withAlpha(.12f));if(beatCount<=64)for(mrs::Tick pos=mrs::ppq;pos<riff.length;pos+=mrs::ppq)g.drawVerticalLine(static_cast<int>(area.getX()+static_cast<float>(pos)*scale),area.getY(),area.getBottom());
        juce::Graphics::ScopedSaveState saved(g);g.reduceClipRegion(area.toNearestInt());for(const auto& e:riff.events){const float x=area.getX()+static_cast<float>(e.start)*scale;const float w=std::max(1.2f,static_cast<float>(e.end-e.start)*scale);const float y=e.pitch?area.getY()+(high==low?(pitchedHeight-height)*.5f:static_cast<float>(high-*e.pitch)*(pitchedHeight-height)/static_cast<float>(high-low)):area.getBottom()-3.f;g.setColour(juce::Colour(e.pitch?accent:secondaryText).withAlpha(.40f+.60f*static_cast<float>(e.velocity)/127.f));g.fillRoundedRectangle(x,y,w,e.pitch?height:2.f,.7f);}
    }
    juce::String getTooltipForRow(int row) override{if(row<0||row>=getNumRows())return {};const auto& e=entries[visible[static_cast<std::size_t>(row)]];auto out=rowTitle(e.riff)+"\n"+groove_riff::string(e.folder);for(const auto& warning:e.riff.warnings)out+="\n"+groove_riff::string(warning);return out;}
private:
    friend void grooveBrowserSmoke();
    void reloadTargetMaps(){
        const auto previous=selectedMapFile;targetMaps.clear(juce::dontSendNotification);targetMaps.addItem("Selected track map",1);mapFiles=root.getSiblingFile("ArticulationMaps").findChildFiles(juce::File::findFiles,false,"*.mrart");int select=1;
        for(int i=0;i<mapFiles.size();++i){targetMaps.addItem(mapFiles[i].getFileNameWithoutExtension(),i+2);if(mapFiles[i]==previous)select=i+2;}targetMaps.setSelectedId(select,juce::dontSendNotification);if(select==1){selectedMapFile=juce::File{};savedMap.reset();}else loadMapChoice();
    }
    void loadMapChoice(){stopPreview();try{const int index=targetMaps.getSelectedId()-2;if(index>=0&&index<mapFiles.size()){auto map=mrs::read_articulations(groove_riff::readBoundedFile(mapFiles[index],1024*1024));savedMap=std::move(map);selectedMapFile=mapFiles[index];}else{savedMap.reset();selectedMapFile=juce::File{};}}catch(const std::exception& e){savedMap.reset();selectedMapFile=juce::File{};targetMaps.setSelectedId(1,juce::dontSendNotification);status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}selectedRowsChanged(list.getSelectedRow());}
    void refreshTarget(){const auto next=target?target():Target{};if(next==current)return;stopPreview();current=next;const auto* t=targetTrack();targetLabel.setText(t?"Instrument: "+groove_riff::string(t->name):"Select an instrument track",juce::dontSendNotification);selectedRowsChanged(list.getSelectedRow());}
    groove_riff::PreparedRiff prepareFor(const groove_riff::Riff& riff,const mrs::Track& track,const std::optional<mrs::ArticulationMap>& map){const auto overrides=map?overridesFor(*map):groove_riff::Overrides{};const int channel=track.midi_output_channel>=0?track.midi_output_channel:std::max(0,track.midi_channel);return groove_riff::prepare(riff,map,overrides,channel);}
    void togglePreview(){
        if(previewActive){stopPreview();return;}refreshTarget();const auto* riff=selected();const auto* track=targetTrack();if(!riff||!track)return;
        try{const auto map=selectedMap();auto prepared=prepareFor(riff->riff,*track,map);if(!prepared.playable()){juce::String diagnostics;for(const auto& e:prepared.blockers)diagnostics+=groove_riff::string(e)+"\n";status.setText(groove_riff::string(prepared.blockers.front()),juce::dontSendNotification);status.setTooltip(diagnostics);return;}
            if(!previewStart||!previewStart(track->id,std::move(prepared.midi),map))throw std::runtime_error("Groove preview unavailable");previewActive=true;playButton.setButtonText("Stop");status.setText("Preview at project tempo",juce::dontSendNotification);
        }catch(const std::exception& e){status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}
    }
    void openMapping(){
        refreshTarget();const auto* entry=selected();const auto map=selectedMap();if(!entry||!map)return;try{const auto overrides=overridesFor(*map);const auto roles=groove_riff::usedRoles(entry->riff);std::vector<std::pair<std::string,std::string>> actions;juce::PopupMenu menu;menu.setLookAndFeel(&getLookAndFeel());
            for(const auto& semantic:roles){juce::PopupMenu sub;const auto* matched=groove_riff::mappedRow(*map,overrides,semantic);actions.emplace_back(semantic,std::string{});sub.addItem(static_cast<int>(actions.size()),"Auto (exact unique name)",true,!overrides.contains(semantic));for(const auto& row:map->rows){actions.emplace_back(semantic,row.id);sub.addItem(static_cast<int>(actions.size()),groove_riff::string(row.name)+" ["+juce::String(row.pitch)+"]",true,matched&&matched->id==row.id);}menu.addSubMenu(groove_riff::string(semantic)+(matched?"":"  !"),sub);}
            if(actions.empty())return;juce::Component::SafePointer<GrooveBrowser> safe(this);menu.showMenuAsync(studioPopupOptions(&mapping),[safe,map,actions](int choice){if(!safe||choice<=0||choice>static_cast<int>(actions.size()))return;try{const auto now=safe->selectedMap();if(!now||groove_riff::mapKey(*now)!=groove_riff::mapKey(*map))throw std::runtime_error("Target articulation map changed");auto assignments=safe->overridesFor(*map);const auto& action=actions[static_cast<std::size_t>(choice-1)];if(action.second.empty())assignments.erase(action.first);else assignments[action.first]=action.second;groove_riff::writeOverrides(safe->root.getSiblingFile("GrooveMappings"),*map,assignments);safe->status.setText("Articulation mapping saved",juce::dontSendNotification);}catch(const std::exception& e){safe->status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}});
        }catch(const std::exception& e){status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}
    }
    void chooseSource(bool directory){if(work.valid())return;try{auto sourceProfile=groove_riff::parseTuning(tuning.getText());juce::Component::SafePointer<GrooveBrowser> safe(this);choose(directory,[safe,sourceProfile](const juce::File& source){if(safe)safe->beginImport(source,sourceProfile);});}catch(const std::exception& e){status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}}
    void beginImport(const juce::File& source,const groove_riff::SourceProfile& sourceProfile){if(work.valid())return;cancel=std::make_shared<std::atomic<bool>>(false);setBusy(true);status.setText("Importing...",juce::dontSendNotification);const auto library=root;const auto state=cancel;work=std::async(std::launch::async,[library,source,sourceProfile,state]{return groove_riff::importLibrary(library,source,sourceProfile,*state);});}
    void setBusy(bool busy){importFile.setEnabled(!busy);importFolder.setEnabled(!busy);tuning.setEnabled(!busy);sourceProfiles.setEnabled(!busy);cancelButton.setEnabled(busy);}
    void filter(){visible.clear();auto find=search.getText().trim();const auto folder=folders.getSelectedId();for(std::size_t i=0;i<entries.size();++i){const auto& e=entries[i];if(folder>1&&(folder-2>=static_cast<int>(folderNames.size())||e.folder!=folderNames[static_cast<std::size_t>(folder-2)]))continue;if(find.isNotEmpty()&&!groove_riff::string(e.riff.name+" "+e.folder+" "+groove_riff::get(e.riff.source,"Category")).containsIgnoreCase(find))continue;visible.push_back(i);}list.updateContent();list.deselectAllRows();list.repaint();}
    void timerCallback() override{if(isShowing())refreshTarget();if(previewActive&&previewState&&!previewState()){previewActive=false;playButton.setButtonText("Play");}if(!work.valid()||work.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;try{auto result=work.get();entries=std::move(result.entries);folderNames.clear();for(const auto& e:entries)if(std::find(folderNames.begin(),folderNames.end(),e.folder)==folderNames.end())folderNames.push_back(e.folder);std::sort(folderNames.begin(),folderNames.end());folders.clear(juce::dontSendNotification);folders.addItem("All folders",1);for(std::size_t i=0;i<folderNames.size();++i)folders.addItem(folderNames[i].empty()?"Root":groove_riff::string(folderNames[i]),static_cast<int>(i)+2);folders.setSelectedId(1,juce::dontSendNotification);filter();auto message=juce::String(static_cast<int>(entries.size()))+" grooves";if(result.imported||result.duplicates||result.failed)message+=" | +"+juce::String(static_cast<int>(result.imported))+" / duplicate "+juce::String(static_cast<int>(result.duplicates))+" / failed "+juce::String(static_cast<int>(result.failed));if(result.cancelled)message+=" | Cancelled";if(result.limited)message+=" | Limit reached";status.setText(message,juce::dontSendNotification);juce::String errors;for(const auto& e:result.errors)errors+=groove_riff::string(e)+"\n";status.setTooltip(errors);}catch(const std::exception& e){status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}setBusy(false);}
    juce::File root;Choose choose;GetTarget target;PreviewStart previewStart;PreviewStop previewStop;PreviewState previewState;bool previewActive{};std::optional<groove_riff::Riff> draggedRiff;std::optional<mrs::ArticulationMap> draggedMap;Target current;juce::Array<juce::File> mapFiles;juce::File selectedMapFile;std::optional<mrs::ArticulationMap> savedMap;std::vector<groove_riff::LibraryEntry> entries;std::vector<std::string> folderNames;std::vector<std::size_t> visible;
    juce::TextButton importFile{"Import file"},importFolder{"Import folder"},cancelButton{"Cancel"},mapping{"Map..."},playButton{"Play"};juce::TextEditor search,tuning;juce::ComboBox folders,targetMaps,sourceProfiles;juce::Label status,targetLabel;juce::ListBox list{"Grooves",this};std::shared_ptr<std::atomic<bool>> cancel=std::make_shared<std::atomic<bool>>(false);std::future<groove_riff::LibraryResult> work;
};
} // namespace ui
