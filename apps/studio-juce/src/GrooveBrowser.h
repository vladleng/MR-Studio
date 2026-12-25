#pragma once
#include "Controls.h"
#include "GrooveInstrumentIdentity.h"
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
    using ResolveProfile=std::function<groove_riff::InstrumentProfile(const mrs::Track&)>;
    GrooveBrowser(juce::File rootPath,Choose choosePath,GetTarget getTarget,PreviewStart start,PreviewStop stop,PreviewState state,ResolveProfile resolve={}):root(std::move(rootPath)),choose(std::move(choosePath)),target(std::move(getTarget)),previewStart(std::move(start)),previewStop(std::move(stop)),previewState(std::move(state)),resolveProfile(std::move(resolve)){
        tooltipReady=true;
        for(auto* c:{static_cast<juce::Component*>(&importFile),static_cast<juce::Component*>(&importFolder),static_cast<juce::Component*>(&cancelButton),static_cast<juce::Component*>(&search),static_cast<juce::Component*>(&folders),static_cast<juce::Component*>(&tuning),static_cast<juce::Component*>(&sourceProfiles),static_cast<juce::Component*>(&list),static_cast<juce::Component*>(&status),static_cast<juce::Component*>(&targetLabel),static_cast<juce::Component*>(&targetMaps),static_cast<juce::Component*>(&playButton)})addAndMakeVisible(c);
        setTitle("Grooves library");importFile.setTitle("Import Ample Sound BRiff file");importFolder.setTitle("Import Ample Sound BRiff folder");search.setTitle("Search grooves");search.setTextToShowWhenEmpty("Search grooves",juce::Colour(secondaryText));tuning.setTitle("Original instrument tuning: string ID=MIDI pitch");tuning.setTextToShowWhenEmpty("Legacy source tuning: ID=MIDI",juce::Colour(secondaryText));tuning.setTooltip("For legacy BRiff only: specify the actual open-string pitches of the source instrument. Leave empty to preserve unresolved notes.");sourceProfiles.setTitle("Source tuning profile for legacy BRiff");sourceProfiles.addItem("Source tuning: not assigned",1);sourceProfiles.addItem("Standard bass 4 strings (EADG)",2);sourceProfiles.addItem("Standard bass 5 strings (BEADG)",3);sourceProfiles.addItem("Custom string pitches",4);sourceProfiles.setSelectedId(1,juce::dontSendNotification);sourceProfiles.onChange=[this]{int choice=sourceProfiles.getSelectedId();if(choice==1)tuning.setText("",false);else if(choice==2)tuning.setText("1=43,2=38,3=33,4=28",false);else if(choice==3)tuning.setText("1=43,2=38,3=33,4=28,5=23",false);else tuning.grabKeyboardFocus();};tuning.onTextChange=[this]{sourceProfiles.setSelectedId(4,juce::dontSendNotification);};
        targetMaps.setTitle("Target instrument profile");targetMaps.addItem("Ample Bass",1);targetMaps.setSelectedId(1,juce::dontSendNotification);targetMaps.onChange=[this]{stopPreview();invalidateDiagnostic();list.repaint();};
        playButton.setTitle("Preview groove through selected track at project tempo (Space in list)");playButton.onClick=[this]{togglePreview();};targetLabel.setFont(Theme::browserFont());targetLabel.setJustificationType(juce::Justification::centredLeft);list.setComponentID("mr-groove-results");
        search.setFont(Theme::browserFont());tuning.setFont(Theme::browserFont());status.setFont(Theme::browserFont());status.setJustificationType(juce::Justification::centredLeft);list.setRowHeight(58);list.setColour(juce::ListBox::backgroundColourId,juce::Colour(contentSurface));
        importFile.onClick=[this]{chooseSource(false);};importFolder.onClick=[this]{chooseSource(true);};cancelButton.onClick=[this]{cancel->store(true);cancelButton.setEnabled(false);};search.onTextChange=[this]{filter();};folders.onChange=[this]{filter();};
        folders.addItem("All folders",1);folders.setSelectedId(1,juce::dontSendNotification);playButton.setEnabled(false);setBusy(true);auto cancelState=cancel;auto library=root;work=std::async(std::launch::async,[library,cancelState]{return groove_riff::loadLibrary(library,*cancelState);});startTimerHz(12);
    }
    ~GrooveBrowser() override{tooltipReady=false;stopPreview();stopTimer();cancel->store(true);list.setModel(nullptr);if(work.valid())work.wait();}
    const groove_riff::LibraryEntry* selected() const{const auto i=list.getSelectedRow();return i>=0&&i<static_cast<int>(visible.size())?&entries[visible[static_cast<std::size_t>(i)]]:nullptr;}
    void resized() override{
        invalidateDiagnostic();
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
        playButton.setBounds(mapControls.removeFromRight(45).reduced(1));targetMaps.setBounds(mapControls.reduced(1));
        status.setBounds(area.removeFromBottom(28).reduced(2));list.setBounds(area.reduced(1));
    }
    void visibilityChanged() override{if(isShowing())refreshTarget();else{invalidateDiagnostic();stopPreview();}}
    groove_riff::InstrumentProfile selectedProfile() const{return activeProfile;}
    groove_riff::InstrumentProfile profileFor(const mrs::Track& track) const{return resolveProfile?resolveProfile(track):groove_riff::trackAmpleBassProfile(track);}
    const mrs::Track* targetTrack() const {if(!current.project||!current.track)return nullptr;const auto found=std::ranges::find(current.project->tracks,*current.track,&mrs::Track::id);return found!=current.project->tracks.end()&&found->kind==mrs::TrackKind::instrument?&*found:nullptr;}
    void selectedRowsChanged(int) override {stopPreview();playButton.setEnabled(selected()!=nullptr&&targetTrack()!=nullptr);}
    void stopPreview(){if(previewActive&&previewStop)previewStop();previewActive=false;playButton.setButtonText("Play");}
    bool hasDrag() const{return draggedRiff.has_value();}
    mrs::Tick dragLength() const{return draggedRiff?draggedRiff->length:0;}
    void clearDrag(){draggedRiff.reset();}
    void dropFeedback(const juce::String& text){status.setText(text.upToFirstOccurrenceOf("\n",false,false),juce::dontSendNotification);status.setTooltip(text);}
    bool dragMapMatches(const mrs::Track&) const{return hasDrag();} // partial/missing maps never prevent a pitched drop
    struct Drop {std::string name;mrs::MidiClip midi;std::optional<mrs::ArticulationMap> map;std::vector<std::string> warnings;};
    Drop takeDrag(const mrs::Track& track){
        stopPreview();groove_riff::require(draggedRiff.has_value(),"No Groove drag source");auto riff=std::move(*draggedRiff);
        const auto profile=profileFor(track);clearDrag();const auto map=track.articulations;
        auto prepared=prepareFor(riff,track,map,profile,false);if(!prepared.playable())throw std::runtime_error(prepared.blockers.empty()?"No playable events":prepared.blockers.front());
        return {std::move(riff.name),std::move(prepared.midi),map,std::move(prepared.warnings)};
    }
    juce::var getDragSourceDescription(const juce::SparseSet<int>& rows) override {if(rows.size()!=1)return {};const int index=rows[0];if(index<0||index>=getNumRows())return {};stopPreview();draggedRiff=entries[visible[static_cast<std::size_t>(index)]].riff;dropFeedback("Drag onto an instrument track");return juce::var("mrs-groove-riff");}
    bool mayDragToExternalWindows() const override{return false;} // private internal riff payload, not a file drag
    int getNumRows() override{return static_cast<int>(visible.size());}
    void paintListBoxItem(int index,juce::Graphics& g,int width,int height,bool selectedRow) override{
        if(index<0||index>=getNumRows())return;const auto& entry=entries[visible[static_cast<std::size_t>(index)]];const auto& riff=entry.riff;
        g.fillAll(juce::Colour(selectedRow?accent:index%2?surface:contentSurface).withAlpha(selectedRow?.40f:1.f));
        auto titleArea=rowTitleBounds(width);
        const auto severity=rowDiagnosticSeverity(index);
        const bool blocked=severity==2;
        if(severity!=0){
            g.setColour(DesignTokens::slate().colour(blocked?ColourRole::error:ColourRole::warning));g.setFont(Theme::browserFont().boldened());
            g.drawText(blocked?juce::String::fromUTF8("×"):juce::String("!"),diagnosticBounds(width),juce::Justification::centred,false);
            titleArea.removeFromRight(14);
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
    static juce::Rectangle<int> rowTitleBounds(int width){return {6,1,std::max(1,width-12),16};}
    static juce::Rectangle<int> diagnosticBounds(int width){auto title=rowTitleBounds(width);return title.removeFromRight(14);}
    static juce::Rectangle<float> rowPreviewBounds(int width,int height){return {6.f,18.f,static_cast<float>(std::max(1,width-12)),static_cast<float>(std::max(1,height-21))};}
    static void paintPreview(juce::Graphics& g,const groove_riff::Riff& riff,juce::Rectangle<float> area){
        if(riff.length<=0||area.isEmpty())return;g.setColour(juce::Colour(panel));g.fillRoundedRectangle(area,2.f);area=area.reduced(2.f);if(area.isEmpty())return;
        // Real timing and pitch contour, not the one-row Groove template view.
        int low=127,high=0;bool effects{};for(const auto& e:riff.events){if(e.pitch){low=std::min(low,*e.pitch);high=std::max(high,*e.pitch);}else effects=true;}if(high<low){low=0;high=0;}const float effectBand=effects?4.f:0.f;const float pitchedHeight=std::max(1.f,area.getHeight()-effectBand);const float range=static_cast<float>(std::max(4,high-low+1));const float height=std::clamp(pitchedHeight/range,1.4f,5.f);const float scale=area.getWidth()/static_cast<float>(riff.length);
        const auto beatCount=riff.length/mrs::ppq;g.setColour(juce::Colour(secondaryText).withAlpha(.12f));if(beatCount<=64)for(mrs::Tick pos=mrs::ppq;pos<riff.length;pos+=mrs::ppq)g.drawVerticalLine(static_cast<int>(area.getX()+static_cast<float>(pos)*scale),area.getY(),area.getBottom());
        juce::Graphics::ScopedSaveState saved(g);g.reduceClipRegion(area.toNearestInt());for(const auto& e:riff.events){const float x=area.getX()+static_cast<float>(e.start)*scale;const float w=std::max(1.2f,static_cast<float>(e.end-e.start)*scale);const float y=e.pitch?area.getY()+(high==low?(pitchedHeight-height)*.5f:static_cast<float>(high-*e.pitch)*(pitchedHeight-height)/static_cast<float>(high-low)):area.getBottom()-3.f;g.setColour(juce::Colour(e.pitch?accent:secondaryText).withAlpha(.40f+.60f*static_cast<float>(e.velocity)/127.f));g.fillRoundedRectangle(x,y,w,e.pitch?height:2.f,.7f);}
    }
    juce::String getTooltipForRow(int row) override{
        // JUCE calls this on the RowComponent under the mouse, not just an
        // arbitrary selected row. Resolve the current pointer in that row.
        return tooltipAt(row,list.getMouseXYRelative());
    }
    void listWasScrolled() override{invalidateDiagnostic();}
private:
    juce::String tooltipAt(int row,juce::Point<int> listPoint){
        if(row<0||row>=getNumRows())return {};
        const auto* viewport=list.getViewport();
        if(viewport==nullptr||viewport->getViewedComponent()==nullptr)return {};
        const auto* content=viewport->getViewedComponent();
        // Transform from the same viewed content which owns JUCE's painted
        // RowComponents. Intersect with the visible viewport (not scrollbar).
        const auto visibleBounds=list.getLocalArea(content,viewport->getViewArea());
        if(!visibleBounds.contains(listPoint))return {};
        const auto rowBounds=list.getLocalArea(content,juce::Rectangle<int>{0,row*list.getRowHeight(),content->getWidth(),list.getRowHeight()});
        const auto badge=diagnosticBounds(rowBounds.getWidth()).translated(rowBounds.getX(),rowBounds.getY());
        if(!badge.contains(listPoint)||rowDiagnosticSeverity(row)==0)return {};
        return diagnosticText(row);
    }
    juce::String diagnosticText(int row){
        const auto profile=selectedProfile();const auto* track=targetTrack();const int channel=track?(track->midi_output_channel>=0?track->midi_output_channel:std::max(0,track->midi_channel)):0;
        if(tooltipRow==row&&tooltipProfile==profile&&tooltipChannel==channel)return tooltipText;
        const auto& e=entries[visible[static_cast<std::size_t>(row)]];
        auto out=rowTitle(e.riff)+"\n"+groove_riff::string(e.folder);
        // Determine actual selected-profile playability lazily, never prepare a
        // full clip in paintListBoxItem or for the whole library on each scroll.
        try{
            const auto prepared=groove_riff::prepareProfile(e.riff,profile,previewMap(profile),channel,true);
            out+="\n"+juce::String(!prepared.playable()?"Preview blocked":prepared.warnings.empty()?"Preview available":"Preview available with warnings");
            for(const auto& blocker:prepared.blockers)out+="\nBlocked: "+groove_riff::string(blocker);
            juce::StringArray messages;for(const auto& warning:prepared.warnings)messages.addIfNotAlreadyThere(groove_riff::string(warning));
            for(const auto& warning:messages)out+="\nWarning: "+warning;
        }catch(const std::exception& error){out+="\nPreview blocked: "+juce::String::fromUTF8(error.what());}
        tooltipRow=row;tooltipProfile=profile;tooltipChannel=channel;tooltipText=out;return out;
    }
    friend void grooveBrowserSmoke();
    void invalidateDiagnostic(){
        tooltipRow=-1;
        tooltipText=juce::String{};
        // JUCE can issue listWasScrolled while the list is constructed or
        // destroyed, before the TooltipWindow member is available.
        if(tooltipReady)tooltips.hideTip();
    }
    bool tooltipReady{};
    static bool hasUnresolvedPitch(const groove_riff::Riff& riff){return std::ranges::any_of(riff.events,[](const auto& event){return event.kind==groove_riff::EventKind::unresolved&&event.velocity>0&&groove_riff::normalizedName(groove_riff::get(event.source,"Muted"))!="true";});}
    int rowDiagnosticSeverity(int row) const{
        if(row<0||row>=static_cast<int>(visible.size()))return 0;
        const auto diagnostic=groove_riff::inspectProfile(entries[visible[static_cast<std::size_t>(row)]].riff,selectedProfile());
        const int base=(!diagnostic.hasPlayableEvents||!diagnostic.blockers.empty())?2:diagnostic.warnings.empty()?0:1;
        const auto actual=previewDiagnostics.find(row);
        return actual==previewDiagnostics.end()?base:std::max(base,actual->second);
    }
    void rememberPreviewDiagnostic(int row,const groove_riff::PreparedRiff& prepared){
        if(row<0||row>=getNumRows())return;
        const int severity=!prepared.playable()?2:prepared.warnings.empty()?0:1;
        if(severity)previewDiagnostics[row]=severity;else previewDiagnostics.erase(row);
        invalidateDiagnostic();list.repaintRow(row);
    }
    std::map<int,int> previewDiagnostics;
    static std::optional<mrs::ArticulationMap> previewMap(groove_riff::InstrumentProfile profile){if(profile==groove_riff::InstrumentProfile::unverified)return {};return groove_riff::profileMap(profile);}
    int tooltipRow{-1},tooltipChannel{-1};groove_riff::InstrumentProfile tooltipProfile{groove_riff::InstrumentProfile::ampleBass};juce::String tooltipText;
    void refreshTarget(){const auto next=target?target():Target{};const bool changed=next!=current;current=next;const auto* t=targetTrack();const auto profile=t?profileFor(*t):groove_riff::InstrumentProfile::unverified;if(!changed&&profile==activeProfile)return;stopPreview();previewDiagnostics.clear();invalidateDiagnostic();activeProfile=profile;targetLabel.setText(t?"Instrument: "+groove_riff::string(t->name):"Select an instrument track",juce::dontSendNotification);selectedRowsChanged(list.getSelectedRow());list.repaint();}
    groove_riff::PreparedRiff prepareFor(const groove_riff::Riff& riff,const mrs::Track& track,const std::optional<mrs::ArticulationMap>& map,groove_riff::InstrumentProfile profile,bool preview){const int channel=track.midi_output_channel>=0?track.midi_output_channel:std::max(0,track.midi_channel);return groove_riff::prepareProfile(riff,profile,map,channel,preview);}
    void togglePreview(){
        if(previewActive){stopPreview();return;}refreshTarget();const auto* riff=selected();const auto* track=targetTrack();if(!riff||!track)return;
        try{const auto profile=selectedProfile();const auto map=previewMap(profile);auto prepared=prepareFor(riff->riff,*track,map,profile,true);rememberPreviewDiagnostic(list.getSelectedRow(),prepared);if(!prepared.playable()){juce::String diagnostics;for(const auto& e:prepared.blockers)diagnostics+=groove_riff::string(e)+"\n";status.setText(prepared.blockers.empty()?juce::String("No playable events"):groove_riff::string(prepared.blockers.front()),juce::dontSendNotification);status.setTooltip(diagnostics);return;}
            if(!previewStart||!previewStart(track->id,std::move(prepared.midi),map))throw std::runtime_error("Groove preview unavailable");previewActive=true;playButton.setButtonText("Stop");juce::String diagnostics="Preview at project tempo";for(const auto& warning:prepared.warnings)diagnostics+="\n"+groove_riff::string(warning);status.setText(prepared.warnings.empty()?juce::String("Preview at project tempo"):juce::String("Preview | Check ! for details"),juce::dontSendNotification);status.setTooltip(diagnostics);
        }catch(const std::exception& e){status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}
    }
    void chooseSource(bool directory){if(work.valid())return;try{auto sourceProfile=groove_riff::parseTuning(tuning.getText());juce::Component::SafePointer<GrooveBrowser> safe(this);choose(directory,[safe,sourceProfile](const juce::File& source){if(safe)safe->beginImport(source,sourceProfile);});}catch(const std::exception& e){status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}}
    void beginImport(const juce::File& source,const groove_riff::SourceProfile& sourceProfile){if(work.valid())return;cancel=std::make_shared<std::atomic<bool>>(false);setBusy(true);status.setText("Importing...",juce::dontSendNotification);const auto library=root;const auto state=cancel;work=std::async(std::launch::async,[library,source,sourceProfile,state]{return groove_riff::importLibrary(library,source,sourceProfile,*state);});}
    void setBusy(bool busy){importFile.setEnabled(!busy);importFolder.setEnabled(!busy);tuning.setEnabled(!busy);sourceProfiles.setEnabled(!busy);cancelButton.setEnabled(busy);}
    void filter(){previewDiagnostics.clear();invalidateDiagnostic();visible.clear();auto find=search.getText().trim();const auto folder=folders.getSelectedId();for(std::size_t i=0;i<entries.size();++i){const auto& e=entries[i];if(folder>1&&(folder-2>=static_cast<int>(folderNames.size())||e.folder!=folderNames[static_cast<std::size_t>(folder-2)]))continue;if(find.isNotEmpty()&&!groove_riff::string(e.riff.name+" "+e.folder+" "+groove_riff::get(e.riff.source,"Category")).containsIgnoreCase(find))continue;visible.push_back(i);}list.updateContent();list.deselectAllRows();list.repaint();}
    void timerCallback() override{if(isShowing())refreshTarget();if(previewActive&&previewState&&!previewState()){previewActive=false;playButton.setButtonText("Play");}if(!work.valid()||work.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;try{auto result=work.get();entries=std::move(result.entries);folderNames.clear();for(const auto& e:entries)if(std::find(folderNames.begin(),folderNames.end(),e.folder)==folderNames.end())folderNames.push_back(e.folder);std::sort(folderNames.begin(),folderNames.end());folders.clear(juce::dontSendNotification);folders.addItem("All folders",1);for(std::size_t i=0;i<folderNames.size();++i)folders.addItem(folderNames[i].empty()?"Root":groove_riff::string(folderNames[i]),static_cast<int>(i)+2);folders.setSelectedId(1,juce::dontSendNotification);filter();auto message=juce::String(static_cast<int>(entries.size()))+" grooves";if(result.imported||result.duplicates||result.failed)message+=" | +"+juce::String(static_cast<int>(result.imported))+" / duplicate "+juce::String(static_cast<int>(result.duplicates))+" / failed "+juce::String(static_cast<int>(result.failed));if(result.cancelled)message+=" | Cancelled";if(result.limited)message+=" | Limit reached";status.setText(message,juce::dontSendNotification);juce::String errors;for(const auto& e:result.errors)errors+=groove_riff::string(e)+"\n";status.setTooltip(errors);}catch(const std::exception& e){status.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);}setBusy(false);}
    juce::File root;Choose choose;GetTarget target;PreviewStart previewStart;PreviewStop previewStop;PreviewState previewState;ResolveProfile resolveProfile;bool previewActive{};std::optional<groove_riff::Riff> draggedRiff;groove_riff::InstrumentProfile activeProfile{groove_riff::InstrumentProfile::unverified};Target current;std::vector<groove_riff::LibraryEntry> entries;std::vector<std::string> folderNames;std::vector<std::size_t> visible;
    juce::TextButton importFile{"Import file"},importFolder{"Import folder"},cancelButton{"Cancel"},playButton{"Play"};juce::TextEditor search,tuning;juce::ComboBox folders,targetMaps,sourceProfiles;juce::Label status,targetLabel;struct Results final:juce::ListBox {
        explicit Results(GrooveBrowser& browser):juce::ListBox("Grooves",&browser),owner(browser){}
        bool keyPressed(const juce::KeyPress& k) override{
            if(k.isKeyCode(juce::KeyPress::spaceKey)&&!k.getModifiers().isAnyModifierKeyDown()){
                if(!spaceHeld){spaceHeld=true;owner.togglePreview();}return true;
            }
            return juce::ListBox::keyPressed(k);
        }
        bool keyStateChanged(bool down) override{
            if(!juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::spaceKey))spaceHeld=false;
            else return true;
            return juce::ListBox::keyStateChanged(down);
        }
        void focusLost(FocusChangeType change) override{spaceHeld=false;juce::ListBox::focusLost(change);}
        GrooveBrowser& owner;bool spaceHeld{};
    };
    Results list{*this};juce::TooltipWindow tooltips{this,600};std::shared_ptr<std::atomic<bool>> cancel=std::make_shared<std::atomic<bool>>(false);std::future<groove_riff::LibraryResult> work;
};
} // namespace ui
