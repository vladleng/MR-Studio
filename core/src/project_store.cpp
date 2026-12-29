#include <cmath>
#include <mrs/arrangement.hpp>
#include <mrs/core.hpp>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace mrs {
void SetMidiOutput::apply(Project& project) const {
    auto it=std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t){return t.id==track_;});
    if(it==project.tracks.end()||it->kind!=TrackKind::instrument)throw std::invalid_argument("MIDI output requires an instrument track");
    it->midi_output=port_;it->midi_output_channel=channel_;
}
void SetMidiInput::apply(Project& project) const {
    auto it=std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t){return t.id==track_;});
    if(it==project.tracks.end()||it->kind!=TrackKind::instrument)throw std::invalid_argument("MIDI input requires an instrument track");
    it->midi_input=port_;it->midi_channel=channel_;it->midi_monitor=monitor_;
}
namespace {
struct EditGuard {
    bool& editing;bool transferred{};
    explicit EditGuard(bool& value) : editing(value) {
        if (editing) throw std::logic_error("reentrant project edit");
        editing = true;
    }
    ~EditGuard() { if(!transferred)editing = false; }
};
}
namespace {
Folder& track_folder(Project& p,const Id& id){
    const auto it=std::find_if(p.folders.begin(),p.folders.end(),[&](const auto& f){return f.id==id;});
    if(it==p.folders.end())throw std::invalid_argument("Unknown track folder");
    return *it;
}
void route_folder_member(Project& p,Track& track){
    if(track.kind==TrackKind::midi)return;
    auto parent=track.folder;
    for(std::size_t depth=0;parent&&depth<p.folders.size();++depth){
        const auto& folder=track_folder(p,*parent);
        if(folder.bus&&folder.bus!=track.id){track.output=folder.bus;track.hardware_outputs.clear();return;}
        parent=folder.parent;
    }
}
}
void MoveTracksToFolder::apply(Project& p) const{
    if(folder_)(void)track_folder(p,*folder_);
    for(const auto& id:tracks_){
        const auto it=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==id;});
        if(it==p.tracks.end())throw std::invalid_argument("Unknown folder member");
        it->folder=folder_;route_folder_member(p,*it);
    }
}
void CreateTrackFolder::apply(Project& p) const{
    if(folder_.name.empty()||folder_.name.size()>4096)throw std::invalid_argument("Invalid folder name");
    if(folder_.bus)throw std::invalid_argument("Link the folder Bus separately");
    p.folders.push_back(folder_);MoveTracksToFolder{tracks_,folder_.id}.apply(p);
}
void UpdateTrackFolder::apply(Project& p) const{
    auto& folder=track_folder(p,id_);
    if(name_!=folder.name&&(name_.empty()||name_.size()>4096))throw std::invalid_argument("Invalid folder name");
    folder.name=name_;folder.collapsed=collapsed_;
}
void RemoveTrackFolder::apply(Project& p) const{
    const auto parent=track_folder(p,id_).parent;
    for(auto& track:p.tracks)if(track.folder==id_)track.folder=parent;
    for(auto& folder:p.folders)if(folder.parent==id_)folder.parent=parent;
    std::erase_if(p.folders,[&](const auto& folder){return folder.id==id_;});
    std::erase_if(p.smart_arrangers,[&](const auto& arranger){return arranger.owner==id_;});
    // Dissolving a folder preserves tracks, clips and the audible Bus routing.
}
void SetSmartArranger::apply(Project& p) const {
    const auto existing = std::find_if(p.smart_arrangers.begin(), p.smart_arrangers.end(),
        [&](const SmartArranger& arranger) { return arranger.id == arranger_.id; });
    if (existing == p.smart_arrangers.end()) p.smart_arrangers.push_back(arranger_);
    else *existing = arranger_;
}
void RemoveSmartArranger::apply(Project& p) const {
    if (!std::erase_if(p.smart_arrangers, [&](const SmartArranger& arranger) { return arranger.id == id_; }))
        throw std::invalid_argument("unknown Smart Arranger");
}
void SetArrangerPart::apply(Project& p) const {
    const auto track = std::find_if(p.tracks.begin(), p.tracks.end(),
        [&](const Track& candidate) { return candidate.id == track_; });
    if (track == p.tracks.end() || track->kind != TrackKind::instrument)
        throw std::invalid_argument("Smart Arranger destination requires an instrument track");
    if (source_) {
        const auto arranger = std::find_if(p.smart_arrangers.begin(), p.smart_arrangers.end(),
            [&](const SmartArranger& candidate) { return candidate.id == source_->arranger; });
        if (arranger == p.smart_arrangers.end())
            throw std::invalid_argument("unknown Smart Arranger");
        if (source_->part != "v1" && source_->part != "v2" && source_->part != "v3" && source_->part != "v4")
            throw std::invalid_argument("unknown Smart Voicing part");
    }
    track->arranger_part = source_;
}
void LinkFolderBus::apply(Project& p) const{
    (void)track_folder(p,folder_);
    if(create_){if(!bus_||create_->id!=*bus_||create_->kind!=TrackKind::bus)throw std::invalid_argument("Invalid new folder Bus");p.tracks.push_back(*create_);}
    if(bus_){const auto it=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==*bus_;});
        if(it==p.tracks.end()||it->kind!=TrackKind::bus)throw std::invalid_argument("Folder output requires a Bus");
        for(const auto& f:p.folders)if(f.id!=folder_&&f.bus==bus_)throw std::invalid_argument("Bus already linked to another folder");}
    track_folder(p,folder_).bus=bus_;
    if(!bus_)return; // detach keeps the existing audible routing
    if(create_)route_folder_member(p,p.tracks.back());
    for(auto& track:p.tracks){auto parent=track.folder;bool member=false;
        for(std::size_t depth=0;parent&&depth<p.folders.size();++depth){if(*parent==folder_){member=true;break;}parent=track_folder(p,*parent).parent;}
        if(member)route_folder_member(p,track);
    }
}
AddTrack::AddTrack(Track track) : track_(std::move(track)) {}
void SetTrackMix::apply(Project& project) const {
    auto track = std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t) { return t.id == track_; });
    if (track == project.tracks.end() || track->kind == TrackKind::midi) throw std::invalid_argument("unknown audio mixer channel");
    mix_.validate(); track->mix = mix_;
}
void SetTrackSends::apply(Project& project) const {
    auto track = std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t) { return t.id == track_; });
    if (track == project.tracks.end() || track->kind == TrackKind::midi) throw std::invalid_argument("unknown audio mixer channel");
    track->sends = sends_;
}
void SetInserts::apply(Project& project) const {
    if (!track_) { project.master_inserts=inserts_; return; }
    const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t) { return t.id == *track_; });
    if (track == project.tracks.end() || track->kind == TrackKind::midi) throw std::invalid_argument("inserts require an existing audio track or bus");
    track->inserts=inserts_;
}
void FreezeInstrument::apply(Project& project) const {
    const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t){return t.id==rendered_.track;});
    if(track==project.tracks.end()||project.freeze_for(track->id)||
       (track->kind!=TrackKind::instrument&&track->kind!=TrackKind::audio)||
       (mode_!=FreezeMode::instrument_only&&mode_!=FreezeMode::with_inserts))
        throw std::invalid_argument("Track changed or cannot be frozen");
    const bool instrument=track->kind==TrackKind::instrument;
    if(instrument&&(track->inserts.empty()||track->inserts.front().kind!=InsertKind::vst3||
                   track->inserts.front().bypass||!track->midi_output.empty()))
        throw std::invalid_argument("Freeze requires an active VST3 instrument without external MIDI output");
    if(!instrument&&track->input_monitor)throw std::invalid_argument("Turn off input monitoring before Freeze");
    const auto count=mode_==FreezeMode::with_inserts?track->inserts.size():instrument?std::size_t{1}:std::size_t{0};
    if(captured_.size()!=count||(mode_==FreezeMode::with_inserts&&count==0))
        throw std::invalid_argument("Freeze requires the complete chain for the selected mode");
    // The captured chain must still be the live chain of this track. Plugin state
    // blobs may differ (they come from the runtime), so identity is compared.
    for(std::size_t i=0;i<captured_.size();++i){
        const auto& live=track->inserts[i];
        if(captured_[i].id!=live.id||captured_[i].kind!=live.kind||
           captured_[i].plugin_path!=live.plugin_path||captured_[i].class_id!=live.class_id)
            throw std::invalid_argument("Instrument changed or cannot be frozen");
    }
    InstrumentFreeze freeze{track->id,rendered_.id,rendered_.start,rendered_.length,mode_,captured_,{}};
    for(const auto& clip:project.clips)if(clip.track==track->id){
        if(clip.midi.has_value()!=instrument)throw std::invalid_argument("Freeze does not support mixed MIDI and audio on this track");
        if(!instrument&&std::any_of(project.ara_bindings.begin(),project.ara_bindings.end(),[&](const auto& b){return b.source==clip.source;}))
            throw std::invalid_argument("Freeze does not support clips with ARA bindings");
        freeze.originals.push_back(clip);
    }
    if(freeze.originals.empty())throw std::invalid_argument("Freeze requires clips on this track");
    track->inserts.erase(track->inserts.begin(),track->inserts.begin()+static_cast<std::ptrdiff_t>(count));
    std::erase_if(project.clips,[&](const auto& clip){return clip.track==track->id;});
    auto rendered=rendered_;
    rendered.color=track->color;
    // Instrument-only Freeze leaves the rest of the insert chain live. Its
    // clip-scoped automation must follow the newly rendered audio; baked
    // parameters remain only on the saved originals to avoid double application.
    if(mode_==FreezeMode::instrument_only){
        const Timeline time(project.time,project.sample_rate);
        for(const auto& clip:freeze.originals){
            const auto mapped=[&](Tick coordinate){
                long double sample{};
                if(clip.midi){
                    const auto tick=clip.midi->start+coordinate-clip.midi->source_offset;
                    if(tick<0)sample=static_cast<long double>(tick)*60*project.sample_rate/(project.time.tempos.front().bpm*ppq);
                    else try{sample=static_cast<long double>(time.to_samples(std::min(tick,max_tick)));}
                    catch(const std::out_of_range&){sample=static_cast<long double>(max_sample);}
                }else sample=static_cast<long double>(clip.start)+
                    static_cast<long double>(coordinate-clip.source_offset)*audio_time_ratio(clip)-
                    (clip.stretch?audio_output_offset(clip):0);
                return static_cast<Tick>(std::llround(std::clamp(sample-rendered.start,-static_cast<long double>(max_sample),static_cast<long double>(max_sample))));
            };
            const auto begin=clip_start(clip,time)-rendered.start,end=clip_end(clip,time)-rendered.start;
            for(const auto& lane:clip.automation){
                if(std::ranges::find(track->inserts,lane.target.instance,&NativeInsert::id)==track->inserts.end())continue;
                auto at=std::ranges::find(rendered.automation,lane.target,&TrackAutomationLane::target);
                if(at==rendered.automation.end()){
                    auto fresh=lane;fresh.points.clear();fresh.clip_regions.clear();fresh.read=false;
                    rendered.automation.push_back(std::move(fresh));at=std::prev(rendered.automation.end());
                }
                at->read|=lane.read&&!clip.muted;
                const auto append=[&](Tick lo,Tick hi,bool read,const std::vector<TrackAutomationPoint>& points){
                    lo=std::max<Tick>({0,begin,lo});hi=std::min<Tick>({rendered.length,end,hi});
                    if(lo>=hi||points.empty())return;
                    ClipAutomationRegion region{lo,hi,read&&lane.read&&!clip.muted,{}};
                    for(auto point:points){
                        point.tick=mapped(point.tick);
                        if(!region.points.empty()&&region.points.back().tick==point.tick)region.points.back()=point;
                        else region.points.push_back(point);
                    }
                    at->clip_regions.push_back(std::move(region));
                };
                if(lane.clip_regions.empty())append(begin,end,true,lane.points);
                else for(const auto& region:lane.clip_regions)append(mapped(region.begin),mapped(region.end),region.read,region.points);
            }
        }
    }
    project.clips.push_back(std::move(rendered));
    project.instrument_freezes.push_back(std::move(freeze));
}
std::optional<Project> FreezeInstrument::undo_baseline(const Project& original) const {
    const auto found=std::find_if(original.tracks.begin(),original.tracks.end(),[&](const auto& t){return t.id==rendered_.track;});
    if(found==original.tracks.end()||captured_.empty()||found->inserts.size()<captured_.size())return std::nullopt;
    if(std::equal(captured_.begin(),captured_.end(),found->inserts.begin()))return std::nullopt;
    auto before=original;
    auto& chain=before.tracks[static_cast<std::size_t>(found-original.tracks.begin())].inserts;
    std::copy(captured_.begin(),captured_.end(),chain.begin());
    if(mode_==FreezeMode::with_inserts)chain.resize(captured_.size());
    return before;
}
void FreezeTracks::apply(Project& project) const {
    for(const auto& step:steps_)step.apply(project);
}
std::optional<Project> FreezeTracks::undo_baseline(const Project& original) const {
    std::optional<Project> before;
    for(const auto& step:steps_){
        const auto captured=step.undo_baseline(original);
        if(!captured)continue;
        if(!before)before=original;
        const auto track=std::find_if(before->tracks.begin(),before->tracks.end(),[&](const auto& t){return t.id==step.track();});
        if(track==before->tracks.end())throw std::invalid_argument("Missing Freeze track");
        const auto authored=std::find_if(captured->tracks.begin(),captured->tracks.end(),[&](const auto& t){return t.id==step.track();});
        if(authored==captured->tracks.end())throw std::invalid_argument("Missing Freeze baseline");
        track->inserts=authored->inserts;
    }
    return before;
}
void UnfreezeInstrument::apply(Project& project) const {
    const auto freeze=std::find_if(project.instrument_freezes.begin(),project.instrument_freezes.end(),[&](const auto& f){return f.track==track_;});
    const auto track=std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t){return t.id==track_;});
    if(freeze==project.instrument_freezes.end()||track==project.tracks.end())
        throw std::invalid_argument("Track is not frozen");
    track->inserts.insert(track->inserts.begin(),freeze->inserts.begin(),freeze->inserts.end());
    std::erase_if(project.clips,[&](const auto& clip){return clip.id==freeze->rendered_clip;});
    project.clips.insert(project.clips.end(),freeze->originals.begin(),freeze->originals.end());
    project.instrument_freezes.erase(freeze);
}
void SetTrackInput::apply(Project& project) const {
    auto track = std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t) { return t.id == track_; });
    if (track == project.tracks.end() || track->kind != TrackKind::audio) throw std::invalid_argument("input requires an audio track");
    track->input = input_; track->input_stereo = stereo_;
}
void SetTrackMonitoring::apply(Project& project) const {
    const auto track = std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t) { return t.id == track_; });
    if (track == project.tracks.end() || track->kind != TrackKind::audio) throw std::invalid_argument("monitor requires an audio track");
    track->input_monitor = enabled_;
}
void SetHardwareOutput::apply(Project& project) const {
    if (!track_) { project.master_outputs = outputs_; return; }
    auto track = std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t) { return t.id == *track_; });
    if (track == project.tracks.end() || track->kind == TrackKind::midi) throw std::invalid_argument("unknown audio mixer channel");
    track->output.reset(); track->hardware_outputs = outputs_;
}
void SetTrackOutput::apply(Project& project) const {
    auto track = std::find_if(project.tracks.begin(),project.tracks.end(),[&](const auto& t) { return t.id == track_; });
    if (track == project.tracks.end() || track->kind == TrackKind::midi) throw std::invalid_argument("unknown audio mixer channel");
    track->hardware_outputs.clear(); track->output = output_; // candidate validation checks type, references and cycles atomically
}
std::string_view AddTrack::name() const { return "Add track"; }
void AddTrack::apply(Project& project) const { project.tracks.push_back(track_); }
RenameTrack::RenameTrack(Id track, std::string name) : track_(std::move(track)), name_(std::move(name)) {}
std::string_view RenameTrack::name() const { return "Rename track"; }
void RenameTrack::apply(Project& project) const {
    auto found = std::find_if(project.tracks.begin(), project.tracks.end(),
                             [this](const auto& track) { return track.id == track_; });
    if (found == project.tracks.end()) throw std::invalid_argument("unknown track");
    found->name = name_;
}
ProjectStore::ProjectStore(Project project, std::size_t history_limit) : history_limit_(history_limit) {
    project.validate();
    if (history_limit_ == 0 || history_limit_ > 10000) throw std::invalid_argument("invalid history limit");
    project_ = std::make_shared<const Project>(std::move(project));
    undo_.reserve(history_limit_);
    redo_.reserve(history_limit_);
}
ProjectState ProjectStore::state() const {
    return {project_, revision_, !undo_.empty(), !redo_.empty(), command_};
}
std::shared_ptr<const Project> ProjectStore::history_target(bool redo) const {
    if (redo) return redo_.empty() ? nullptr : redo_.back().after;
    return undo_.empty() ? nullptr : undo_.back().before;
}
std::string_view ProjectStore::history_name(bool redo) const {
    const auto& history=redo?redo_:undo_;
    return history.empty()?std::string_view{}:std::string_view(history.back().name);
}
void ProjectStore::publish() { changes_.publish(state()); }
class ProjectStore::Transaction final:public IProjectTransaction {
public:
    Transaction(ProjectStore& owner,std::shared_ptr<const Project> next,std::vector<Edit> undo,std::vector<Edit> redo,std::string name)
        :owner_(owner),project_(std::move(next)),undo_(std::move(undo)),redo_(std::move(redo)),name_(std::move(name)),revision_(owner.revision_+1),event_{project_,revision_,!undo_.empty(),!redo_.empty(),name_}{}
    ~Transaction()override{rollback();}
    void commit()noexcept override{if(committed_||finished_)return;swap();committed_=true;}
    void finish()override{if(!committed_||finished_)throw std::logic_error("uncommitted project transaction");owner_.changes_.publish(std::move(event_));finished_=true;owner_.editing_=false;}
    void rollback()noexcept override{if(finished_)return;if(committed_)swap();committed_=false;finished_=true;owner_.editing_=false;}
private:
    void swap()noexcept{project_.swap(owner_.project_);undo_.swap(owner_.undo_);redo_.swap(owner_.redo_);name_.swap(owner_.command_);std::swap(revision_,owner_.revision_);}
    ProjectStore& owner_;std::shared_ptr<const Project> project_;std::vector<Edit> undo_,redo_;std::string name_;std::uint64_t revision_;ProjectState event_;bool committed_{},finished_{};
};
std::unique_ptr<IProjectTransaction> ProjectStore::prepare_transaction(const ICommand* command,std::optional<bool> history){
    EditGuard guard(editing_);auto undo=undo_,redo=redo_;std::shared_ptr<const Project> next;std::string name;
    if(history){auto& from=*history?redo:undo;auto& to=*history?undo:redo;if(from.empty())return {};
        const auto item=from.back();next=*history?item.after:item.before;name=(*history?"Redo: ":"Undo: ")+item.name;to.push_back(item);from.pop_back();
    }else{if(!command)throw std::invalid_argument("missing project command");auto candidate=*project_;command->apply(candidate);candidate.validate();if(candidate==*project_)return {};
        next=std::make_shared<const Project>(std::move(candidate));name=command->name();
        auto before=project_;
        if(auto captured=command->undo_baseline(*before)){captured->validate();before=std::make_shared<const Project>(std::move(*captured));}
        if(undo.size()==history_limit_){undo.erase(undo.begin());}
        undo.push_back({std::move(before),next,name});redo.clear();}
    undo.reserve(history_limit_);redo.reserve(history_limit_);
    auto result=std::make_unique<Transaction>(*this,std::move(next),std::move(undo),std::move(redo),std::move(name));guard.transferred=true;return result;
}
std::unique_ptr<IProjectTransaction> ProjectStore::prepare_projection(const ICommand* command) {
    EditGuard guard(editing_);if(!command)throw std::invalid_argument("missing projection command");
    auto candidate=*project_;command->apply(candidate);candidate.validate();if(candidate==*project_)return {};
    auto next=std::make_shared<const Project>(std::move(candidate));
    auto result=std::make_unique<Transaction>(*this,std::move(next),undo_,redo_,std::string(command->name()));
    guard.transferred=true;return result;
}
void ProjectStore::execute(const ICommand& command) {
    {
        EditGuard guard(editing_);
        auto candidate = *project_;
        command.apply(candidate);
        candidate.validate();
        if (candidate == *project_) return; // no-op preserves revision/redo
        auto after = std::make_shared<const Project>(std::move(candidate));
        auto name = std::string(command.name());
        auto current_name = name; // prepare all potentially throwing allocations
        auto before=project_;
        if(auto captured=command.undo_baseline(*before)){captured->validate();before=std::make_shared<const Project>(std::move(*captured));}
        Edit edit{std::move(before), after, std::move(name)};
        if (undo_.size() == history_limit_) undo_.erase(undo_.begin());
        undo_.push_back(std::move(edit));
        redo_.clear();
        project_ = std::move(after);
        command_ = std::move(current_name);
        ++revision_;
    }
    publish();
}
bool ProjectStore::undo() {
    {
        EditGuard guard(editing_);
        if (undo_.empty()) return false;
        auto name = "Undo: " + undo_.back().name;
        const auto before = undo_.back().before;
        redo_.push_back(std::move(undo_.back()));
        undo_.pop_back();
        project_ = before;
        command_ = std::move(name);
        ++revision_;
    }
    publish();
    return true;
}
bool ProjectStore::redo() {
    {
        EditGuard guard(editing_);
        if (redo_.empty()) return false;
        auto name = "Redo: " + redo_.back().name;
        const auto after = redo_.back().after;
        undo_.push_back(std::move(redo_.back()));
        redo_.pop_back();
        project_ = after;
        command_ = std::move(name);
        ++revision_;
    }
    publish();
    return true;
}
Connection ProjectStore::subscribe(std::function<void(const ProjectState&)> callback) {
    return changes_.subscribe(std::move(callback));
}
} // namespace mrs
