#pragma once
#include "Desktop.h"
#include "LiveStudioExportContext.h"
#include "ObjectPalette.h"
#include <algorithm>
#include <cmath>
#include <chrono>
#include <atomic>
#include <future>
#include <filesystem>

namespace ui {
struct VideoCopy {
    mrs::LoopRange interval;
    juce::String actual;
    bool camera{};
    std::function<bool(juce::File,juce::File,bool,std::stop_token)> publish;
};
#ifdef MRS_VIDEO
inline VideoCopy prepareVideoCopy(const mrs::Project&,mrs::LoopRange);
#endif
// Dedicated Studio modal window. No model writes from the worker. Vendor
// processor/ARA creation and destruction stay with the control owner.
class ExportAudioPanel final : public juce::Component,private juce::Timer {
    friend void exportAudioSmoke();
    friend void videoSmoke(std::function<void(juce::String)>);
    kit::MRButton audioTab{"Export Audio"},videoTab{"Export Video"};
    juce::ComboBox container,streams;
    juce::Label streamsLabel;
    int audioRange{1};
    bool videoMode{};
    std::optional<VideoCopy> video;
    std::future<VideoCopy> probe;
    std::shared_ptr<const mrs::Project> videoSource;
    void selectVideo([[maybe_unused]] bool on){
#ifdef MRS_VIDEO
        if(busy || liveExport || videoMode==on)return;
        if(on)audioRange=range.getSelectedId();
        videoMode=on;
        audioTab.setToggleState(!on,juce::dontSendNotification);
        videoTab.setToggleState(on,juce::dontSendNotification);
        wav.setVisible(!on);mp3.setVisible(!on);
        container.setVisible(on);streams.setVisible(on);
        range.setSelectedId(on?2:audioRange,juce::dontSendNotification);
        range.setEnabled(!on);
        subheading.setText(on?"Start snaps to a keyframe. Video is copied without re-encoding.":"Render the Master signal directly to disk.",juce::dontSendNotification);
        formatLabel.setText(on?"VIDEO FORMAT":"OUTPUT FORMAT",juce::dontSendNotification);
        streamsLabel.setVisible(on);
        finished=false;reveal.setVisible(false);barValue=0.;bar.repaint();
        metrics.setText({},juce::dontSendNotification);detail.setText({},juce::dontSendNotification);
        operation.setText("Ready to export",juce::dontSendNotification);
        video.reset();
        if(on && ranges[1]){
            videoSource=owner.project();
            operation.setText("Checking video...",juce::dontSendNotification);
            probe=std::async(std::launch::async,[p=videoSource,r=*ranges[1]]{return prepareVideoCopy(*p,r);});
            audioTab.setEnabled(false);startTimerHz(20);
        }else if(on)detail.setText("Set unique Start and End markers over the video.",juce::dontSendNotification);
        updateRange();
#endif
    }
    using Plan=mrs::desktop::Application::PreparedMasterExport;
    using Result=mrs::audio::WavExportResult;
    using Clock=std::chrono::steady_clock;
    Desktop& owner;
    const bool liveExport;
    juce::Component trackList;
    juce::Viewport trackViewport;
    static juce::Colour stemTrackColour(const mrs::Track& track){
        return juce::Colour(0xff000000|track.color.value_or(ObjectPalette::defaultClip));
    }
    class StemColourStrip final : public juce::Component {
    public:
        explicit StemColourStrip(juce::Colour c):colour(c){setInterceptsMouseClicks(false,false);}
        void paint(juce::Graphics& g)override{g.fillAll(colour);}
        const juce::Colour colour;
    };
    struct StemRow {
        mrs::Id id;
        std::unique_ptr<juce::ToggleButton> toggle;
        bool eligible{};
        std::unique_ptr<StemColourStrip> strip;
        std::unique_ptr<juce::ComboBox> destination;
    };
    void layoutStemRows(int rowHeight){
        for(std::size_t i=0;i<stemRows.size();++i){
            const auto y=static_cast<int>(i)*rowHeight;
            stemRows[i].strip->setBounds(4,y+3,5,rowHeight-6);
            auto bounds=juce::Rectangle<int>(14,y,std::max(1,trackList.getWidth()-18),rowHeight);
            if(assignmentMode()) {
                stemRows[i].destination->setBounds(bounds.removeFromRight(bounds.getWidth()/2).reduced(2,1));
                bounds.removeFromRight(6);
            }
            stemRows[i].toggle->setBounds(bounds);
        }
    }
    std::vector<StemRow> stemRows;
    juce::Label trackHeading;
    juce::TextButton selectAll{"All"},selectNone{"None"};
    juce::Label heading,subheading,formatLabel,nameLabel,folderLabel,rangeLabel,speedLabel,durationLabel,operation,metrics,detail;
    juce::TextButton wav{"WAV   |   48 kHz / 24 bit"},mp3{"MP3   |   320 kbps CBR"},browse{"Browse..."},start{"Export"},cancel{"Cancel"},reveal{"Open folder"};
    juce::TextEditor name,folder;
    juce::ComboBox range,renderSpeed,liveDestination,updateItem,liveRenderMode;
    juce::ComboBox playbackGroup;
    juce::Label playbackLabel,assignmentStatus;
    juce::TextButton reloadShow{"Reload Show"},checkAssignments{"Check assignments"};
    juce::StringArray playbackIds,channelIds;
    std::optional<live::StudioShowPreview> showPreview;
    juce::String previewError;
    juce::ToggleButton transferSections{"Sections"},transferChords{"Chords"},transferTiming{"Timing / Length"};
    juce::String portableFolder,showFile;
    juce::StringArray updateIds,emptyUpdateIds;
    std::string updateDigest;
    bool previousUpdateMode{};
    bool appendSections{true},appendChords{true};
    bool updateSections{},updateChords{},updateTiming{};
    bool stereoMixMode()const{return liveExport&&liveRenderMode.getSelectedId()==2;}
    bool updateMode() const {return liveExport&&liveDestination.getSelectedId()==3;}
    bool directMode() const {return liveExport&&(liveDestination.getSelectedId()==1||updateMode());}
    bool assignmentMode()const{return directMode()&&!stereoMixMode();}
    juce::String selectedPlaybackId()const {
        const auto id=playbackGroup.getSelectedId();
        return id>0&&id<=playbackIds.size()?playbackIds[id-1]:juce::String();
    }
    std::vector<live::StudioStemAssignment> selectedAssignments()const {
        std::vector<live::StudioStemAssignment> result;
        for(const auto& row:stemRows)if(row.eligible&&row.toggle->getToggleState()) {
            const auto id=row.destination->getSelectedId();
            result.push_back({row.id,id>0&&id<=channelIds.size()?channelIds[id-1]:juce::String()});
        }
        return result;
    }
    void refreshAssignmentChannels() {
        channelIds=showPreview?live::studioPlaybackChannels(showPreview->document.interfaceState,selectedPlaybackId()):juce::StringArray();
        for(auto& row:stemRows) {
            row.destination->clear(juce::dontSendNotification);
            row.destination->setTextWhenNothingSelected("Choose Playback channel");
            for(int i=0;i<channelIds.size();++i) {
                const auto channel=live::find(showPreview->document.interfaceState,"channels",channelIds[i]);
                row.destination->addItem(channel["name"].toString()+" ["+channelIds[i].substring(0,8)+"]",i+1);
            }
        }
        updateRange();
    }
    void validateAssignment(const live::StudioPlaybackAssignment& assignment,
                            std::span<const mrs::Id> selected) const {
        if(!showPreview||folder.getText()!=showFile)
            throw std::runtime_error("Choose a saved Show and confirm stem assignments");
        const auto& state=showPreview->document.interfaceState;
        assignment.validate(state,selected);
        if(updateMode()&&selectedUpdateId().isNotEmpty())
            live::validateStudioUpdateSlots(state,selectedUpdateId(),assignment);
    }
    void requireCurrentAssignmentShow() {
        if(!showPreview)
            throw std::runtime_error(previewError.isNotEmpty()?previewError.toStdString():"Choose a saved Show");
        try {
            showPreview->requireCurrent();
        }catch(const std::exception& error) {
            previewError=juce::String::fromUTF8(error.what());
            showPreview.reset();
            throw;
        }
    }
    void checkAssignmentMap() {
        try {
            requireCurrentAssignmentShow();
            const auto selected=selectedTracks();
            const live::StudioPlaybackAssignment assignment{selectedPlaybackId(),selectedAssignments()};
            validateAssignment(assignment,selected);
            assignmentStatus.setText(juce::String(static_cast<int>(assignment.stems.size()))+" stems assigned; no conflicts.",juce::dontSendNotification);
        }catch(const std::exception& error) {
            start.setEnabled(false);
            assignmentStatus.setText(juce::String::fromUTF8(error.what()),juce::dontSendNotification);
        }
    }
    juce::String selectedUpdateId()const{
        const auto id=updateItem.getSelectedId();
        return id>0&&id<=updateIds.size()?updateIds[id-1]:juce::String();
    }
    void refreshUpdateItems(){
        updateItem.clear(juce::dontSendNotification);updateIds.clear();emptyUpdateIds.clear();updateDigest.clear();
        showPreview.reset();previewError.clear();playbackIds.clear();playbackGroup.clear(juce::dontSendNotification);
        refreshAssignmentChannels();
        if(!directMode())return;
        if(updateMode())transferTiming.setToggleState(updateTiming,juce::dontSendNotification);
        updateItem.setTextWhenNothingSelected("Choose existing Item");
        if(showFile.isEmpty())return;
        try{
            showPreview=live::StudioShowPreview::read(juce::File(showFile));
            const auto& state=showPreview->document.interfaceState;
            playbackIds=live::studioPlaybackGroups(state);
            for(int i=0;i<playbackIds.size();++i)
                playbackGroup.addItem(live::find(state,"channels",playbackIds[i])["name"].toString()+" ["+playbackIds[i].substring(0,8)+"]",i+1);
            if(!updateMode()){updateRange();return;}
            for(const auto& entry:*state["items"].getArray()){
                const auto itemId=entry["id"].toString();
                const auto mixId=live::studioStereoMixId(*owner.project());
                if(!live::studioUpdateModeCompatible(state,itemId,stereoMixMode(),
                    juce::String::fromUTF8(mixId.value.c_str())))continue;
                const bool empty=live::studioEmptyUpdateTarget(state,itemId);
                updateIds.add(itemId);
                if(empty)emptyUpdateIds.add(itemId);
                // Duplicate titles are legal. Show a stable ID suffix and
                // retain the complete identity behind the menu entry.
                updateItem.addItem(entry["name"].toString()+(empty?" (Empty)":"")+"  ["+itemId+"]",updateIds.size());
            }
            updateDigest=showPreview->digest;
            detail.setText(updateIds.isEmpty()?"No compatible Items for this render mode.":"Choose an empty or previously exported Item and optional musical data.",juce::dontSendNotification);
        }catch(const std::exception& error){
            updateItem.clear(juce::dontSendNotification);updateIds.clear();emptyUpdateIds.clear();updateDigest.clear();
            previewError=juce::String::fromUTF8(error.what());
            showPreview.reset();playbackIds.clear();playbackGroup.clear(juce::dontSendNotification);refreshAssignmentChannels();
            detail.setText(juce::String::fromUTF8(error.what()),juce::dontSendNotification);
        }
    }
    double barValue{};
    juce::ProgressBar bar{barValue};
    std::array<std::optional<mrs::LoopRange>,3> ranges;
    std::unique_ptr<juce::FileChooser> chooser;
    std::shared_ptr<Plan> plan;
    struct Progress {
        std::atomic<mrs::Sample> processed{},total{},written{};
        std::atomic<float> conversion{-1.f};
        std::atomic<bool> publishing{false},copyingVideo{false};
        std::stop_source stop;
    };
    std::shared_ptr<Progress> progress;
    std::future<Result> work;
    Clock::time_point started{};
    juce::File output;
    int format{1};
    bool busy{},finished{},waitingForPitch{};
    std::shared_ptr<const mrs::Project> waitingProject;
    std::uint64_t waitingRevision{};
    static juce::String timeText(double seconds){
        if(!std::isfinite(seconds)||seconds<0)return "--:--";
        const auto s=static_cast<juce::int64>(std::min(seconds,359999.));
        return juce::String(s/60).paddedLeft('0',2)+":"+juce::String(s%60).paddedLeft('0',2);
    }
    void labelText(juce::Label& l,const juce::String& text,bool secondary=true){
        l.setText(text,juce::dontSendNotification);
        if(owner.standaloneLive){l.setFont(secondary?Theme::detailFont():Theme::browserFont());
            l.setColour(juce::Label::textColourId,juce::Colour(secondary?secondaryText:primaryText));}
        else configureStudioDialogLabel(l,secondary?StudioDialogText::secondary:StudioDialogText::body);
        l.setJustificationType(juce::Justification::centredLeft);addAndMakeVisible(l);
    }
    std::optional<mrs::LoopRange> selectedRange()const{
        if(videoMode)return video?std::optional{video->interval}:std::nullopt;
        const auto id=range.getSelectedId();return id>=1&&id<=3?ranges[static_cast<std::size_t>(id-1)]:std::nullopt;
    }
    std::vector<mrs::Id> selectedTracks()const{
        std::vector<mrs::Id> ids;
        for(const auto& row:stemRows)if(row.eligible&&row.toggle->getToggleState())ids.push_back(row.id);
        return ids;
    }
    void setAllTracks(bool selected){
        for(auto& row:stemRows)if(row.eligible)row.toggle->setToggleState(selected,juce::dontSendNotification);
        updateRange();
    }
    void selectFormat(int id){
        format=id;wav.setToggleState(id==1,juce::dontSendNotification);mp3.setToggleState(id==2,juce::dontSendNotification);
        updateRange();
    }
    void updateRange(){
        const auto r=selectedRange();
        const auto seconds=r?static_cast<double>(r->end-r->start)/owner.project()->sample_rate:0.;
        const auto selected=liveExport?selectedTracks().size():0;
        const auto mode=stereoMixMode()?juce::String("Stereo Mix / Master FX"):liveExport?juce::String(static_cast<int>(selected))+" stems / before Master FX":juce::String("Master Out");
        durationLabel.setText(r?"Duration  "+timeText(seconds)+"    |    "+mode:"Selected range is unavailable",juce::dontSendNotification);
        if(videoMode)durationLabel.setText(video?"Actual range  "+video->actual+"   |   "+timeText(seconds):"",juce::dontSendNotification);
        const bool validItem=updateMode()?selectedUpdateId().isNotEmpty()&&!updateDigest.empty():name.getText().trim().isNotEmpty();
        bool validAssignment=true;
        for(auto& row:stemRows) {
            row.destination->setVisible(assignmentMode());
            row.destination->setEnabled(!busy&&row.eligible&&row.toggle->getToggleState()&&!channelIds.isEmpty());
            const auto destinationId=row.destination->getSelectedId();
            row.destination->setTooltip(destinationId>0&&destinationId<=channelIds.size()?channelIds[destinationId-1]:"Choose an existing Playback channel");
        }
        playbackGroup.setTooltip(selectedPlaybackId());
        if(assignmentMode()) {
            juce::String message;
            if(previewError.isNotEmpty())message=previewError;
            else if(!showPreview)message="Choose a saved Show to read its Playback channels.";
            else if(playbackIds.isEmpty())message="No Playback groups. Create one in MR Live, save, then Reload Show.";
            else if(selectedPlaybackId().isEmpty())message="Choose Playback, then assign each selected Studio track.";
            else if(channelIds.isEmpty())message="No stem channels. Add them in MR Live, save, then Reload Show.";
            else {
                try {
                    const auto ids=selectedTracks();
                    validateAssignment({selectedPlaybackId(),selectedAssignments()},ids);
                }catch(const std::exception& error) {
                    message=juce::String::fromUTF8(error.what());
                }
            }
            validAssignment=message.isEmpty();
            assignmentStatus.setText(validAssignment?"All selected stems have a destination.":message,juce::dontSendNotification);
        }
        start.setEnabled(!busy&&r.has_value()&&(!liveExport||stereoMixMode()||(selected>0&&selected<=32))&&validItem&&folder.getText().trim().isNotEmpty()&&
            (!directMode()||juce::File(folder.getText()).existsAsFile())&&validAssignment);
        if(liveExport&&!stereoMixMode()&&selected>32)durationLabel.setText("MR Live supports up to 32 stems",juce::dontSendNotification);
    }
    void enableSettings(bool enabled){
        for(auto* c:std::array<juce::Component*,7>{&wav,&mp3,&browse,&name,&folder,&range,&renderSpeed})c->setEnabled(enabled);
        audioTab.setEnabled(enabled);videoTab.setEnabled(enabled&&!owner.project()->video.empty());
        container.setEnabled(enabled);streams.setEnabled(enabled);
        if(videoMode)range.setEnabled(false);
        if(liveExport){
            selectAll.setEnabled(enabled&&!stereoMixMode());selectNone.setEnabled(enabled&&!stereoMixMode());
            liveDestination.setEnabled(enabled);updateItem.setEnabled(enabled);liveRenderMode.setEnabled(enabled);
            playbackGroup.setEnabled(enabled);reloadShow.setEnabled(enabled);checkAssignments.setEnabled(enabled);
            transferSections.setEnabled(enabled);transferChords.setEnabled(enabled);transferTiming.setEnabled(enabled&&updateMode());
            for(auto& row:stemRows)row.toggle->setEnabled(enabled&&row.eligible&&!stereoMixMode());
        }
        updateRange();
    }
    void releasePlan(){
        if(plan){auto p=std::move(plan);owner.app.finish_master_export(p);}
    }
    void begin(){
        if(busy)return;
        const auto r=selectedRange();if(!r)return;
        auto ids=selectedTracks();
        const bool mix=stereoMixMode();
        if(mix)ids={live::studioStereoMixId(*owner.project())};
        if(liveExport&&ids.empty())return;
        try{
            std::optional<live::StudioPlaybackAssignment> assignment;
            if(assignmentMode()) {
                requireCurrentAssignmentShow();
                assignment.emplace(live::StudioPlaybackAssignment{selectedPlaybackId(),selectedAssignments()});
                validateAssignment(*assignment,ids);
            }
            if(owner.app.recording()||owner.app.engine()->state().playback==mrs::PlaybackState::playing)throw std::runtime_error("Stop playback or recording before export");
            if(!owner.app.pitch_export_ready()){
                const auto snapshot=owner.app.services().projects->state();
                waitingProject=snapshot.project;waitingRevision=snapshot.revision;
                waitingForPitch=true;busy=true;finished=false;enableSettings(false);
                reveal.setVisible(false);cancel.setEnabled(true);cancel.setButtonText("Cancel Export");
                started=Clock::now();barValue=0.;
                operation.setText("Preparing MR Pitch...",juce::dontSendNotification);
                detail.setText("Waiting for the latest note corrections.",juce::dontSendNotification);
                metrics.setText({},juce::dontSendNotification);
                startTimerHz(10);return;
            }
            const bool updating=updateMode();
            const auto targetItemId=selectedUpdateId();
            const auto previewDigest=assignment?showPreview->digest:updateDigest;
            const auto filename=name.getText().trim();
            const bool direct=directMode();
            if(updating&&(targetItemId.isEmpty()||previewDigest.empty()||folder.getText()!=showFile))
                throw std::runtime_error("Choose a Show and its existing Item before updating");
            if(!updating&&(filename.isEmpty()||(!direct&&(filename!=juce::File::createLegalFileName(filename)||filename=="."||filename==".."))))
                throw std::invalid_argument("Enter a valid filename without a directory");
            if(!juce::File::isAbsolutePath(folder.getText()))throw std::invalid_argument("Choose an absolute output directory");
            const juce::File directory(folder.getText());
            if(videoMode && owner.project()!=videoSource)throw std::runtime_error("Project changed. Reopen export.");
            const auto extension=videoMode?(container.getSelectedId()==1?".mov":".mp4"):(format==1?".wav":".mp3");
            output=direct?directory:directory.getChildFile(liveExport?filename:filename+extension);
            if(direct) {
                if(!output.existsAsFile()||!output.hasFileExtension("mrlive"))
                    throw std::runtime_error("Choose an existing .mrlive Show");
            } else {
                if(output.exists())throw std::runtime_error("Output already exists. Choose another name.");
                const auto made=directory.createDirectory();if(made.failed())throw std::runtime_error(made.getErrorMessage().toStdString());
            }
            std::optional<LiveDocument> livePackage;
            const auto sourceProject=mix?live::studioStereoMixMetadata(owner.project()):owner.project();
            const bool sections=transferSections.getToggleState(),chords=transferChords.getToggleState();
            const bool timing=updating&&transferTiming.getToggleState();
            if(liveExport&&!direct)livePackage=live::studioExportDocument(*sourceProject,r->start,r->end,filename,ids,output,sections,chords);
            if(direct&&!updating)(void)live::studioExportContext(*sourceProject,r->start,r->end,filename,sections,chords);
            busy=true;finished=false;enableSettings(false);reveal.setVisible(false);cancel.setButtonText("Cancel Export");
            barValue=0.;operation.setText("Preparing project and plugins...",juce::dontSendNotification);
            detail.setText({},juce::dontSendNotification);metrics.setText({},juce::dontSendNotification);
            if(!liveExport&&!videoMode){owner.view.exportFormat=format;owner.view.exportRange=range.getSelectedId();owner.saveSettings();}
            // This phase intentionally stays on the control thread (ARA/VST3).
            // No general message-loop pumping while preparing the graph.
            started=Clock::now();
            const auto speed=renderSpeed.getSelectedId()==2?mrs::OfflineRenderSpeed::realtime:mrs::OfflineRenderSpeed::fast;
            plan=liveExport&&!mix?owner.app.prepare_stem_export(r->start,r->end,ids,speed):
                owner.app.prepare_master_export(r->start,r->end,speed);
            progress=std::make_shared<Progress>();
            const auto state=progress;const auto job=plan;
            const auto destination=std::filesystem::path(output.getFullPathName().toWideCharPointer());
            const bool isMp3=format==2;
            const bool stems=liveExport;
            work=std::async(std::launch::async,[copy=video,out=output,camera=streams.getSelectedId()==2,job,state,destination,isMp3,stems,direct,updating,mix,targetItemId,previewDigest,sourceProject,ids,r,filename,sections,chords,timing,assignment=std::move(assignment),livePackage=std::move(livePackage)]()->Result{
                mrs::audio::WavExportCallbacks callbacks;
                callbacks.stop=state->stop.get_token();
                callbacks.continue_render=[state](const auto& p){
                    state->processed.store(p.processed);state->total.store(p.total);state->written.store(p.written);
                    return !state->stop.stop_requested();
                };
                callbacks.continue_conversion=[state](float p){state->conversion.store(p);return !state->stop.stop_requested();};
                const auto renderBatch=[&](const std::filesystem::path& path){
                    if(!mix)return job->export_stem_wavs(path,callbacks);
                    // Same atomic batch writer, but one actual Master output.
                    return mrs::audio::export_stem_wavs24(path,job->rate(),job->end()-job->begin(),1,
                        [job](const mrs::audio::OfflineStemRenderCallbacks& sink){
                            return job->render({[&](std::span<const float> block){sink.write_stem(0,block);},sink.continue_render});
                        },callbacks);
                };
                if(direct){
                    live::StudioShowExportTarget target(live::mediaJuceFile(destination));
                    if(updating||assignment)target.requirePreviewDigest(previewDigest);
                    const auto* map=assignment?&*assignment:nullptr;
                    // The renderer owns its own staging/rename contract. Use
                    // an exclusive private directory, never the target Show.
                    struct Scratch {
                        std::filesystem::path root;
                        explicit Scratch(std::filesystem::path p):root(std::move(p)) {
                            if(!std::filesystem::create_directory(root))
                                throw std::runtime_error("Cannot reserve export staging directory");
                        }
                        ~Scratch(){std::error_code ec;std::filesystem::remove_all(root,ec);}
                    };
                    Scratch scratch(live::mediaFsPath(juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getChildFile("MRStudio-export-"+juce::Uuid().toString())));
                    const auto staged=scratch.root/"stems";
                    const auto batch=renderBatch(staged);
                    Result aggregate{};
                    for(const auto& stem:batch.stems){
                        aggregate.frames=stem.frames;
                        aggregate.peak=std::max(aggregate.peak,stem.peak);
                        aggregate.clipped_samples+=stem.clipped_samples;
                    }
                    if(batch.completed&&!state->stop.stop_requested()){
                        state->publishing.store(true);
                        aggregate.completed=updating?
                            target.publishUpdate(*sourceProject,r->start,r->end,targetItemId,ids,
                                live::mediaJuceFile(staged),state->stop.get_token(),sections,chords,timing,map).has_value():
                            target.publish(*sourceProject,r->start,r->end,filename,ids,
                                live::mediaJuceFile(staged),sections,chords,state->stop.get_token(),map).has_value();
                    }
                    return aggregate;
                }
                if(stems){
                    // Serialize relative paths against the FINAL location,
                    // then write these bytes inside the private staging folder.
                    // No file referring to a temporary path is published.
                    const auto finalFile=juce::File(juce::String(destination.wstring().c_str())).getChildFile("Item.mrlive");
                    callbacks.finalize_stems=[&](const std::filesystem::path& staged){
                        // Rename only inside private staging; two passes avoid
                        // collisions with renderer-reserved stem-N.wav names.
                        const auto names=live::studioPortableWavNames(*sourceProject,ids);
                        const auto scratch=staged/".names";
                        if(!std::filesystem::create_directory(scratch))throw std::runtime_error("Cannot prepare portable WAV names");
                        for(std::size_t i=0;i<names.size();++i){
                            const auto numbered="stem-"+std::to_string(i+1)+".wav";
                            std::filesystem::rename(staged/numbered,scratch/numbered);
                        }
                        for(std::size_t i=0;i<names.size();++i)
                            std::filesystem::rename(scratch/("stem-"+std::to_string(i+1)+".wav"),staged/live::mediaComponent(names[i]));
                        std::filesystem::remove(scratch);
                        const auto json=juce::JSON::toString(livePackage->json(finalFile),false,17);
                        if(json.getNumBytesAsUTF8()>live::maximumShowBytes)throw std::runtime_error("MR Live show exceeds 64 MiB");
                        const auto file=juce::File(juce::String(staged.wstring().c_str())).getChildFile("Item.mrlive");
                        juce::FileOutputStream stream(file);
                        if(stream.failedToOpen()||!stream.write(json.toRawUTF8(),json.getNumBytesAsUTF8()))
                            throw std::runtime_error("Cannot write staged MR Live document");
                        stream.flush();
                        if(stream.getStatus().failed())throw std::runtime_error("Cannot finalize staged MR Live document");
                    };
                    const auto batch=renderBatch(destination);
                    Result aggregate{};
                    aggregate.completed=batch.completed;
                    for(const auto& stem:batch.stems){
                        aggregate.frames=stem.frames;
                        aggregate.peak=std::max(aggregate.peak,stem.peak);
                        aggregate.clipped_samples+=stem.clipped_samples;
                    }
                    return aggregate;
                }
                const mrs::audio::MasterRenderSource source=[job](const auto& cb){return job->render(cb);};
                if(copy){
                    juce::TemporaryFile mixFile(".wav");
                    auto result=mrs::audio::export_wav24(std::filesystem::path(mixFile.getFile().getFullPathName().toWideCharPointer()),
                        job->rate(),job->end()-job->begin(),source,callbacks);
                    if(result.completed){
                        state->copyingVideo.store(true);
                        result.completed=copy->publish(out,mixFile.getFile(),camera,callbacks.stop);
                    }
                    return result;
                }
                return isMp3?mrs::audio::export_mp3(destination,job->rate(),job->end()-job->begin(),source,callbacks):
                             mrs::audio::export_wav24(destination,job->rate(),job->end()-job->begin(),source,callbacks);
            });
            operation.setText(liveExport&&!mix?"Rendering selected stems...":"Rendering Master Out...",juce::dontSendNotification);
            startTimerHz(10);
        }catch(const std::exception& e){
            juce::String reason=juce::String::fromUTF8(e.what());
            try{releasePlan();}catch(const std::exception& restore){reason+=" | "+juce::String::fromUTF8(restore.what());}
            busy=false;enableSettings(true);cancel.setButtonText("Close");operation.setText("Export failed",juce::dontSendNotification);
            updateRange();detail.setText(reason,juce::dontSendNotification);
        }
    }
    void finishPitchWait(){
        stopTimer();waitingForPitch=false;waitingProject.reset();busy=false;
        cancel.setEnabled(true);cancel.setButtonText("Close");enableSettings(true);
    }
    void timerCallback()override{
        if(probe.valid()){
            if(probe.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
            stopTimer();audioTab.setEnabled(true);
            try{
                video=probe.get();
                streams.setItemEnabled(2,video->camera);
                if(!video->camera)streams.setSelectedId(1,juce::dontSendNotification);
                operation.setText("Ready to export",juce::dontSendNotification);
            }catch(const std::exception& ex){
                operation.setText("Export failed",juce::dontSendNotification);
                detail.setText(juce::String::fromUTF8(ex.what()),juce::dontSendNotification);
            }
            updateRange();return;
        }
        if(waitingForPitch){
            try{
                const auto snapshot=owner.app.services().projects->state();
                if(snapshot.project!=waitingProject||snapshot.revision!=waitingRevision)
                    throw std::runtime_error("Project changed while preparing export. Start export again.");
                if(Clock::now()-started>=std::chrono::minutes(5))
                    throw std::runtime_error("MR Pitch preparation timed out before export");
                if(owner.app.pitch_export_ready()){
                    finishPitchWait();begin();return;
                }
                const auto status=owner.app.stretch_status();
                barValue=std::clamp(static_cast<double>(status.progress),0.,.95);
                bar.repaint();
                return;
            }catch(const std::exception& e){
                finishPitchWait();operation.setText("Export failed",juce::dontSendNotification);
                detail.setText(juce::String::fromUTF8(e.what()),juce::dontSendNotification);return;
            }
        }
        if(!busy||!work.valid())return;
        const auto elapsed=std::chrono::duration<double>(Clock::now()-started).count();
        const auto total=progress->total.load(),processed=progress->processed.load();
        const auto converting=progress->conversion.load();
        const bool hasConversion=format==2||plan->rate()!=48000;
        const double rendered=total>0?std::clamp(static_cast<double>(processed)/static_cast<double>(total),0.,1.):0.;
        barValue=converting>=0?.85+.15*static_cast<double>(converting):rendered*(hasConversion?.85:1.);
        // Rendering/conversion is not publication. Never display a finished
        // progress bar before the worker confirms that the output was saved.
        barValue=std::clamp(barValue,0.,.95);
        operation.setText(progress->stop.stop_requested()?"Cancelling...":progress->copyingVideo.load()?"Copying video and writing audio tracks...":progress->publishing.load()?"Publishing Item to Show...":converting>=0?"Encoding / converting audio...":liveExport&&!stereoMixMode()?"Rendering selected stems...":"Rendering Master Out...",juce::dontSendNotification);
        const auto remaining=barValue>.001?elapsed*(1./barValue-1.): -1.;
        const auto speed=elapsed>0?static_cast<double>(processed)/plan->rate()/elapsed:0.;
        metrics.setText("Elapsed  "+timeText(elapsed)+"     Remaining  ~"+timeText(remaining)+"     Speed  "+juce::String(speed,1)+"x",juce::dontSendNotification);
        if(work.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
        stopTimer();
        Result result{};juce::String error;
        try{result=work.get();}catch(const std::exception& e){error=juce::String::fromUTF8(e.what());}catch(...){error="Unknown export error";}
        try{releasePlan();}catch(const std::exception& e){error+=" | Audio restart: "+juce::String::fromUTF8(e.what());}
        busy=false;finished=result.completed;
        if(result.completed) {
            barValue=1.;
            metrics.setText("Elapsed  "+timeText(elapsed)+"     Remaining  00:00     Speed  "+juce::String(speed,1)+"x",juce::dontSendNotification);
        }
        // Keep the fill and completion text in sync even after our timer stops.
        bar.repaint();
        enableSettings(true);cancel.setButtonText("Close");cancel.setEnabled(true);
        if(error.isNotEmpty()){operation.setText(result.completed?"File saved; audio restart failed":"Export failed",juce::dontSendNotification);reveal.setVisible(result.completed);detail.setText(error,juce::dontSendNotification);}
        else if(result.completed){
            operation.setText(liveExport&&!stereoMixMode()?"Stem export complete":"Export complete",juce::dontSendNotification);reveal.setVisible(true);
            detail.setText(result.clipped_samples?"Warning: "+juce::String(static_cast<juce::int64>(result.clipped_samples))+" clipped samples; no normalization applied.": updateMode()?"Existing Item updated.":directMode()?"New Item added to Show Browser.":liveExport?"MR Live document and WAV stems saved.":"File saved successfully.",juce::dontSendNotification);
        }else{operation.setText("Export cancelled",juce::dontSendNotification);detail.setText(liveExport?"Incomplete stems removed.":"Incomplete file removed.",juce::dontSendNotification);}
        // Publication changes the Show digest. Confirm the Item and
        // assignments again before publishing against the new Show.
        if(result.completed&&(updateMode()||assignmentMode())){
            const auto resultDetail=detail.getText();
            refreshUpdateItems();
            detail.setText(resultDetail,juce::dontSendNotification);
        }
        updateRange();repaint();
    }
public:
    explicit ExportAudioPanel(Desktop& d,bool forLive=false):owner(d),liveExport(forLive){
        setComponentID(liveExport?"export-to-live":"export-audio");
        if(!owner.standaloneLive){configureStudioDialogPanel(*this);configureStudioDialogPrimary(start);}
        labelText(heading,liveExport?"Export to MR Live":"Stereo mixdown",false);if(owner.standaloneLive)heading.setFont(Theme::browserFont().withHeight(23.f));else configureStudioDialogLabel(heading,StudioDialogText::heading);
        labelText(subheading,liveExport?"Constant tempo / meter only. Export begins at a bar boundary.":"Render the Master signal directly to disk.");
        labelText(formatLabel,liveExport?"STEREO WAV  /  48 kHz  /  24 bit":"OUTPUT FORMAT");labelText(nameLabel,liveExport?"ITEM / FOLDER NAME":"FILE NAME");
        labelText(folderLabel,"DESTINATION");labelText(rangeLabel,"EXPORT RANGE");
        labelText(durationLabel,"");labelText(operation,"Ready to export",false);labelText(metrics,"");labelText(detail,"");
        for(auto* c:std::array<juce::Component*,10>{&wav,&mp3,&browse,&name,&folder,&range,&start,&cancel,&reveal,&bar})addAndMakeVisible(*c);
#ifdef MRS_VIDEO
        if(!liveExport){
            addAndMakeVisible(audioTab);addAndMakeVisible(videoTab);
            audioTab.setToggleState(true,juce::dontSendNotification);
            videoTab.setEnabled(!owner.project()->video.empty());
            audioTab.onClick=[this]{selectVideo(false);};videoTab.onClick=[this]{selectVideo(true);};
            labelText(streamsLabel,"AUDIO TRACKS");streamsLabel.setVisible(false);
            addChildComponent(container);addChildComponent(streams);
            container.setTitle("Video format");streams.setTitle("Audio tracks");
            container.addItem("MOV  /  PCM 24-bit",1);container.addItem("MP4  /  AAC",2);
            streams.addItem("Master mix",1);streams.addItem("Master mix + separate camera",2);
            container.setSelectedId(1,juce::dontSendNotification);streams.setSelectedId(1,juce::dontSendNotification);
            reveal.setButtonText("Show file");
        }
#endif
        addAndMakeVisible(renderSpeed);
        renderSpeed.setComponentID("export-render-speed");
        renderSpeed.setTitle("Render speed");
        renderSpeed.addItem("Fast Offline",1);
        renderSpeed.addItem("Real Time (1×)",2);
        renderSpeed.setSelectedId(1,juce::dontSendNotification);
        renderSpeed.setTooltip("Choose Fast Offline or render in real time (1×). Both write directly to disk.");
        if(!liveExport)labelText(speedLabel,"RENDER SPEED");
        wav.setRadioGroupId(721);mp3.setRadioGroupId(721);
        wav.onClick=[this]{selectFormat(1);};mp3.onClick=[this]{selectFormat(2);};
        start.setColour(juce::TextButton::buttonColourId,juce::Colour(0xff496e98));
        if(owner.standaloneLive){
            bar.setColour(juce::ProgressBar::foregroundColourId,juce::Colour(0xff648db8));
            bar.setColour(juce::ProgressBar::backgroundColourId,juce::Colour(background));
        }else configureStudioProgressBar(bar);
        const auto p=owner.project();const mrs::Timeline time(p->time,p->sample_rate);
        if(liveExport){
            wav.setVisible(false);mp3.setVisible(false);
            labelText(playbackLabel,"PLAYBACK  /  SAVED SHOW");labelText(assignmentStatus,"");
            addAndMakeVisible(playbackGroup);addAndMakeVisible(reloadShow);addAndMakeVisible(checkAssignments);
            playbackGroup.setComponentID("export-playback-group");playbackGroup.setTitle("Playback group");
            playbackGroup.setTextWhenNothingSelected("Choose Playback");
            reloadShow.setComponentID("export-reload-show");checkAssignments.setComponentID("export-check-assignments");
            reloadShow.setTooltip("Read the latest saved .mrlive and confirm assignments again. Unsaved Live edits are not read.");
            reloadShow.onClick=[this]{refreshUpdateItems();updateRange();};
            playbackGroup.onChange=[this]{refreshAssignmentChannels();};
            checkAssignments.onClick=[this]{checkAssignmentMap();};
            addAndMakeVisible(liveDestination);addAndMakeVisible(liveRenderMode);addAndMakeVisible(transferSections);addAndMakeVisible(transferChords);
            liveRenderMode.addItem("Multitrack Stems",1);liveRenderMode.addItem("Stereo Mix",2);
            liveRenderMode.setSelectedId(1,juce::dontSendNotification);
            liveRenderMode.setTooltip("Multitrack: selected Master-routed tracks, before Master FX. Stereo Mix: full Master output including Master FX.");
            addAndMakeVisible(transferTiming);transferTiming.setVisible(false);
            transferTiming.setTooltip("Update tempo, meter and duration. Timing changes that conflict with manual audio require reconciliation.");
            addAndMakeVisible(updateItem);updateItem.setVisible(false);
            liveDestination.addItem("New Item in Show",1);liveDestination.addItem("Portable Item",2);
            liveDestination.addItem("Update Item",3);
            updateItem.onChange=[this]{
                transferTiming.setToggleState(emptyUpdateIds.contains(selectedUpdateId())||updateTiming,juce::dontSendNotification);
                updateRange();
            };
            transferTiming.onClick=[this]{
                if(updateMode()&&!emptyUpdateIds.contains(selectedUpdateId()))updateTiming=transferTiming.getToggleState();
            };
            liveDestination.setSelectedId(1,juce::dontSendNotification);
            transferSections.setToggleState(true,juce::dontSendNotification);
            transferChords.setToggleState(true,juce::dontSendNotification);
            labelText(trackHeading,"SELECT TRACKS  /  MASTER ROUTES");
            addAndMakeVisible(selectAll);addAndMakeVisible(selectNone);
            addAndMakeVisible(trackViewport);trackViewport.setViewedComponent(&trackList,false);
            trackViewport.setScrollBarsShown(true,false);
            for(const auto& track:p->tracks){
                const bool eligible=track.kind!=mrs::TrackKind::midi&&!track.output&&track.hardware_outputs.empty()&&track.midi_output.empty();
                juce::String kind=track.kind==mrs::TrackKind::audio?"Audio":track.kind==mrs::TrackKind::instrument?"Instrument":track.kind==mrs::TrackKind::bus?"Bus":"MIDI";
                auto title=juce::String::fromUTF8(track.name.c_str())+"  |  "+kind;
                if(!eligible)title+="  (unsupported route)";
                else if(track.kind==mrs::TrackKind::bus)title+="  (includes all inputs)";
                if(track.mix.mute)title+="  [Muted]";
                if(track.mix.solo)title+="  [Solo]";
                auto toggle=std::make_unique<juce::ToggleButton>(title);
                toggle->setEnabled(eligible);
                toggle->setTooltip(title);
                toggle->onClick=[this]{updateRange();};
                auto strip=std::make_unique<StemColourStrip>(stemTrackColour(track));
                auto destination=std::make_unique<juce::ComboBox>();
                destination->setComponentID("export-stem-destination-"+juce::String::fromUTF8(track.id.value.c_str()));
                destination->setTitle("Playback channel for "+juce::String::fromUTF8(track.name.c_str()));
                destination->onChange=[this]{updateRange();};
                trackList.addAndMakeVisible(*destination);
                trackList.addAndMakeVisible(*strip);trackList.addAndMakeVisible(*toggle);
                stemRows.push_back({track.id,std::move(toggle),eligible,std::move(strip),std::move(destination)});
            }
            selectAll.onClick=[this]{setAllTracks(true);};selectNone.onClick=[this]{setAllTracks(false);};
            start.setButtonText("Export Item");
        }
        mrs::Sample end{};for(const auto& c:p->clips)end=std::max(end,c.midi?time.to_samples(c.midi->start+c.midi->length):c.start+c.length);
        if(end>0)ranges[0]=mrs::LoopRange{0,end};
        std::optional<mrs::Sample> first,last;bool ambiguous=false;
        for(const auto& marker:p->markers){
            const auto text=juce::String::fromUTF8(marker.name.c_str()).trim().toLowerCase();
            if(text=="start"){if(first)ambiguous=true;first=time.to_samples(marker.tick);}
            if(text=="end"){if(last)ambiguous=true;last=time.to_samples(marker.tick);}
        }
        if(!ambiguous&&first&&last&&*last>*first)ranges[1]=mrs::LoopRange{*first,*last};
        ranges[2]=owner.app.engine()->state().loop;
        if(!ranges[2]&&owner.arrangement)ranges[2]=owner.arrangement->rememberedLoop();
        if(ranges[2]&&ranges[2]->end<=ranges[2]->start)ranges[2].reset();
        range.addItem("Entire Project",1);range.addItem("Between Start / End Markers",2);range.addItem("Loop Range",3);
        for(int id=1;id<=3;++id)range.setItemEnabled(id,ranges[static_cast<std::size_t>(id-1)].has_value());
        const auto requested=liveExport?(ranges[1]?2:1):juce::jlimit(1,3,owner.view.exportRange);
        range.setSelectedId(ranges[static_cast<std::size_t>(requested-1)]?requested:1,juce::dontSendNotification);
        name.setText(juce::File::createLegalFileName(juce::String::fromUTF8(p->title.c_str())),false);
        const auto root=owner.app.path().empty()?juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("MR Studio"):
            juce::File(juce::String(owner.app.path().parent_path().wstring().c_str()));
        portableFolder=root.getChildFile(owner.standaloneLive?"Exports":"Mixdown").getFullPathName();
        folder.setReadOnly(true);
        const auto configureDestination=[this]{
            folder.setText(directMode()?showFile:portableFolder,false);
            folderLabel.setText(directMode()?"DESTINATION SHOW (.mrlive)":"DESTINATION",juce::dontSendNotification);
            nameLabel.setText(updateMode()?"EXISTING ITEM":directMode()?"ITEM NAME":liveExport?"ITEM / FOLDER NAME":"FILE NAME",juce::dontSendNotification);
            name.setVisible(!updateMode());updateItem.setVisible(updateMode());
            if(updateMode()!=previousUpdateMode){
                if(updateMode()){
                    appendSections=transferSections.getToggleState();appendChords=transferChords.getToggleState();
                    transferSections.setToggleState(updateSections,juce::dontSendNotification);
                    transferChords.setToggleState(updateChords,juce::dontSendNotification);
                }else{
                    updateSections=transferSections.getToggleState();updateChords=transferChords.getToggleState();
                    if(!emptyUpdateIds.contains(selectedUpdateId()))updateTiming=transferTiming.getToggleState();
                    transferSections.setToggleState(appendSections,juce::dontSendNotification);
                    transferChords.setToggleState(appendChords,juce::dontSendNotification);
                }
                previousUpdateMode=updateMode();
            }
            transferSections.setVisible(liveExport);transferChords.setVisible(liveExport);transferTiming.setVisible(liveExport);
            transferTiming.setToggleState(updateMode()?updateTiming:true,juce::dontSendNotification);
            transferTiming.setEnabled(updateMode());
            start.setButtonText(updateMode()?"Update Item":liveExport?"Export Item":"Export");
            for(auto* c:std::array<juce::Component*,5>{&playbackGroup,&playbackLabel,&reloadShow,&assignmentStatus,&checkAssignments})c->setVisible(assignmentMode());
            refreshUpdateItems();
            updateRange();resized();
        };
        liveDestination.onChange=configureDestination;
        liveRenderMode.onChange=[this]{
            const bool visible=!stereoMixMode();
            trackHeading.setVisible(visible);trackViewport.setVisible(visible);selectAll.setVisible(visible);selectNone.setVisible(visible);
            for(auto* c:std::array<juce::Component*,5>{&playbackGroup,&playbackLabel,&reloadShow,&assignmentStatus,&checkAssignments})c->setVisible(assignmentMode());
            refreshUpdateItems();
            updateRange();resized();
        };
        configureDestination();
        browse.onClick=[this]{
            const bool direct=directMode();
            const auto initial=direct&&showFile.isEmpty()?juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                .getChildFile("MR Studio").getChildFile("Lives"):juce::File(folder.getText());
            chooser=std::make_unique<juce::FileChooser>(direct?"Choose MR Live Show":"Export destination",initial,direct?"*.mrlive":"*",true);
            juce::Component::SafePointer<ExportAudioPanel> safe(this);
            chooser->launchAsync(juce::FileBrowserComponent::openMode|(direct?juce::FileBrowserComponent::canSelectFiles:juce::FileBrowserComponent::canSelectDirectories),
                [safe,direct](const juce::FileChooser& c){if(safe&&c.getResult()!=juce::File()){
                    const auto path=c.getResult().getFullPathName();
                    if(direct)safe->showFile=path;else safe->portableFolder=path;
                    if(safe->directMode()==direct){
                        safe->folder.setText(path,false);
                        if(direct)safe->refreshUpdateItems();
                        safe->updateRange();
                    }
                }});
        };
        range.onChange=[this]{updateRange();};name.onTextChange=[this]{updateRange();};
        start.onClick=[this]{begin();};cancel.onClick=[this]{requestClose();};
        reveal.onClick=[this]{if(finished){output.revealToUser();}};reveal.setVisible(false);
        selectFormat(liveExport?1:owner.view.exportFormat);setSize(liveExport?700:580,liveExport?700:500);
    }
    ~ExportAudioPanel()override{
        stopTimer();chooser.reset();if(progress)progress->stop.request_stop();
        if(work.valid()){try{(void)work.get();}catch(...){}}
        try{releasePlan();}catch(...){}
    }
    bool keyPressed(const juce::KeyPress& key)override{if(key.getKeyCode()==juce::KeyPress::escapeKey){requestClose();return true;}return false;}
    void requestClose(){
        if(waitingForPitch){
            // Cancel this export request, not the editor's independent PCM
            // preparation. No file or offline plan has been opened yet.
            finishPitchWait();barValue=0.;bar.repaint();
            operation.setText("Export cancelled",juce::dontSendNotification);
            detail.setText("No output created.",juce::dontSendNotification);return;
        }
        if(busy){if(progress)progress->stop.request_stop();cancel.setEnabled(false);return;}
        if(auto* window=findParentComponentOfClass<juce::DocumentWindow>()){window->exitModalState(0);window->setVisible(false);}
    }
    void paint(juce::Graphics& g)override{
        g.fillAll(juce::Colour(owner.standaloneLive?0xff242529:studioDialogBackground));g.setColour(juce::Colour(separatorColour));
        g.drawHorizontalLine(liveExport?69:72,16.f,static_cast<float>(getWidth()-16));
    }
    void resized()override{
        if(liveExport){
            auto area=getLocalBounds().reduced(16);
            auto header=area.removeFromTop(29);
            formatLabel.setBounds(header.removeFromRight(205));
            heading.setBounds(header);subheading.setBounds(area.removeFromTop(22));area.removeFromTop(8);
            auto renderOptions=area.removeFromTop(28);
            liveRenderMode.setBounds(renderOptions.removeFromLeft(renderOptions.getWidth()/2-4));
            renderOptions.removeFromLeft(8);
            renderSpeed.setBounds(renderOptions);
            area.removeFromTop(6);
            folderLabel.setBounds(area.removeFromTop(18));auto destination=area.removeFromTop(28);
            browse.setBounds(destination.removeFromRight(84));destination.removeFromRight(6);folder.setBounds(destination);
            area.removeFromTop(6);
            if(assignmentMode()) {
                playbackLabel.setBounds(area.removeFromTop(18));
                auto playback=area.removeFromTop(28);
                reloadShow.setBounds(playback.removeFromRight(100));playback.removeFromRight(6);playbackGroup.setBounds(playback);
                assignmentStatus.setBounds(area.removeFromTop(38));
                area.removeFromTop(4);
            }
            liveDestination.setBounds(area.removeFromTop(28));area.removeFromTop(6);
            auto fields=area.removeFromTop(47);
            auto item=fields.removeFromLeft(fields.getWidth()/2-4);fields.removeFromLeft(8);
            nameLabel.setBounds(item.removeFromTop(18));
            if(updateMode())updateItem.setBounds(item);else name.setBounds(item);
            rangeLabel.setBounds(fields.removeFromTop(18));range.setBounds(fields);
            durationLabel.setBounds(area.removeFromTop(22));
            auto musical=area.removeFromTop(24);
            transferTiming.setBounds(musical.removeFromLeft(170));
            transferSections.setBounds(musical.removeFromLeft(110));transferChords.setBounds(musical.removeFromLeft(110));
            auto footer=area.removeFromBottom(32);
            start.setBounds(footer.removeFromRight(120));footer.removeFromRight(8);cancel.setBounds(footer.removeFromRight(118));reveal.setBounds(footer.removeFromLeft(106));
            if(assignmentMode())checkAssignments.setBounds(footer.reduced(8,0));
            auto result=area.removeFromBottom(112);
            operation.setBounds(result.removeFromTop(23));bar.setBounds(result.removeFromTop(14));metrics.setBounds(result.removeFromTop(23));detail.setBounds(result);
            if(!stereoMixMode()){
                auto tracks=area.removeFromTop(25);
                selectNone.setBounds(tracks.removeFromRight(64));tracks.removeFromRight(5);
                selectAll.setBounds(tracks.removeFromRight(64));trackHeading.setBounds(tracks);
                trackViewport.setBounds(area.reduced(0,3));
                trackList.setSize(std::max(1,trackViewport.getWidth()-18),std::max(1,static_cast<int>(stemRows.size())*26));
                layoutStemRows(26);
            }
            return;
        }
        auto area=getLocalBounds().reduced(16);
        auto tabs=area.removeFromTop(28);
        if(audioTab.isVisible()){
            audioTab.setBounds(tabs.removeFromLeft(tabs.getWidth()/2-4));tabs.removeFromLeft(8);videoTab.setBounds(tabs);
        }else heading.setBounds(tabs);
        subheading.setBounds(area.removeFromTop(22));area.removeFromTop(10);
        formatLabel.setBounds(area.removeFromTop(18));
        if(!liveExport){
            auto formats=area.removeFromTop(36);
            wav.setBounds(formats.removeFromLeft(formats.getWidth()/2-4));formats.removeFromLeft(8);mp3.setBounds(formats);
            streamsLabel.setBounds(formatLabel.getBounds().withLeft(mp3.getX()));
            container.setBounds(wav.getBounds());streams.setBounds(mp3.getBounds());
        }
        if(liveExport){liveDestination.setBounds(area.removeFromTop(28));}
        area.removeFromTop(8);
        const auto itemControls=[&]{
            nameLabel.setBounds(area.removeFromTop(18));
            const auto bounds=area.removeFromTop(28);
            if(updateMode())updateItem.setBounds(bounds);else name.setBounds(bounds);
            area.removeFromTop(8);
        };
        if(!updateMode())itemControls();
        folderLabel.setBounds(area.removeFromTop(18));auto destination=area.removeFromTop(28);
        browse.setBounds(destination.removeFromRight(92));destination.removeFromRight(8);folder.setBounds(destination);area.removeFromTop(8);
        if(updateMode())itemControls();
        auto renderOptions=area.removeFromTop(46);
        auto exportRange=renderOptions.removeFromLeft(renderOptions.getWidth()/2-4);
        renderOptions.removeFromLeft(8);
        rangeLabel.setBounds(exportRange.removeFromTop(18));range.setBounds(exportRange);
        speedLabel.setBounds(renderOptions.removeFromTop(18));renderSpeed.setBounds(renderOptions);
        durationLabel.setBounds(area.removeFromTop(24));
        if(directMode()){
            auto musical=area.removeFromTop(26);
            transferSections.setBounds(musical.removeFromLeft(110));transferChords.setBounds(musical.removeFromLeft(110));
            if(updateMode())transferTiming.setBounds(musical.removeFromLeft(170));
        }
        auto footer=area.removeFromBottom(34);start.setBounds(footer.removeFromRight(liveExport?120:100));footer.removeFromRight(8);cancel.setBounds(footer.removeFromRight(124));reveal.setBounds(footer.removeFromLeft(110));
        if(liveExport){
            auto trackHeader=area.removeFromTop(28);
            selectNone.setBounds(trackHeader.removeFromRight(65));trackHeader.removeFromRight(6);
            selectAll.setBounds(trackHeader.removeFromRight(65));trackHeading.setBounds(trackHeader);
            area.removeFromTop(4);
            trackViewport.setBounds(area.removeFromTop(std::max(0,area.getHeight()-124)));
            trackList.setSize(std::max(1,trackViewport.getWidth()-18),std::max(1,static_cast<int>(stemRows.size())*30));
            layoutStemRows(30);
        }
        area.removeFromTop(6);operation.setBounds(area.removeFromTop(23));bar.setBounds(area.removeFromTop(12));metrics.setBounds(area.removeFromTop(23));detail.setBounds(area);
    }
};
}
