#include <mrs/pitch.hpp>
#include <mrs/arrangement.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace mrs::pitch {
namespace {
bool digest(const std::string& value){
    return value.size()==64&&value.find_first_not_of("0123456789abcdef")==std::string::npos;
}
void validate(const Analysis& a){
    const auto& k=a.key;
    if(!digest(k.source_sha256)||!digest(k.recipe)||k.sample_rate<8000||k.sample_rate>768000||k.source_frames<=0||k.source_frames>max_sample||
       a.notes.size()>max_pitch_notes_per_clip||a.frames.size()>4000000)
        throw std::invalid_argument("Invalid pitch analysis identity or size");
    Sample end{};
    for(const auto& n:a.notes){
        if(n.begin<end||n.end<=n.begin||n.end>k.source_frames||!std::isfinite(n.midi_pitch)||n.midi_pitch<0||n.midi_pitch>127)
            throw std::invalid_argument("Invalid pitch analysis note");
        end=n.end;
    }
    Sample previous=-1;
    for(const auto& f:a.frames){
        if(f.source_sample<=previous||f.source_sample>=k.source_frames||!std::isfinite(f.hz)||f.hz<0||
           !std::isfinite(f.confidence)||f.confidence<0||f.confidence>1)
            throw std::invalid_argument("Invalid pitch analysis frame");
        previous=f.source_sample;
    }
}
}
std::shared_ptr<const Analysis> AnalysisCache::publish(Analysis value){
    validate(value);
    const std::lock_guard lock(mutex_);
    if(closed_)throw std::logic_error("MR Pitch analysis cache is closed");
    for(const auto& entry:entries_)if(entry->key==value.key){
        if(*entry!=value)throw std::invalid_argument("Conflicting pitch analysis for identical key");
        return entry;
    }
    auto entry=std::make_shared<const Analysis>(std::move(value));
    entries_.push_back(entry);
    return entry;
}
std::shared_ptr<const Analysis> AnalysisCache::find(const PitchAnalysisKey& key) const{
    const std::lock_guard lock(mutex_);
    if(closed_)return {};
    for(const auto& entry:entries_)if(entry->key==key)return entry;
    return {};
}
void AnalysisCache::clear(){
    const std::lock_guard lock(mutex_);
    entries_.clear();
}
void AnalysisCache::close(){
    const std::lock_guard lock(mutex_);
    entries_.clear();
    closed_=true;
}
bool AnalysisCache::closed() const{
    const std::lock_guard lock(mutex_);
    return closed_;
}
Session::Session(std::shared_ptr<const Project> project):project_(std::move(project)){
    if(!project_)throw std::invalid_argument("Missing MR Pitch project");
    project_id_=project_->id;
}
Session::~Session(){close();}
void Session::update(std::shared_ptr<const Project> project){
    if(closed_)throw std::logic_error("MR Pitch project session is closed");
    if(!project||project->id!=project_id_)throw std::invalid_argument("MR Pitch session cannot change project identity");
    project_=std::move(project);
}
void Session::close(){
    if(closed_)return;
    closed_=true;
    cancellation_.request_stop();
    project_.reset();
    cache_->close();
}
std::shared_ptr<const Clip> Session::find(const Id& id) const noexcept{
    if(closed_||!project_)return {};
    const auto snapshot=project_;
    const auto at=std::find_if(snapshot->clips.begin(),snapshot->clips.end(),[&](const auto& c){return c.id==id&&c.pitch.has_value();});
    return at==snapshot->clips.end()?std::shared_ptr<const Clip>{}:std::shared_ptr<const Clip>(snapshot,&*at);
}
std::vector<InstanceView> Session::instances(const Id& active_track) const{
    std::vector<InstanceView> result;
    if(closed_||!project_)return result;
    for(const auto& track:project_->tracks)for(const auto& clip:project_->clips){
        if(clip.track!=track.id||!clip.pitch)continue;
        const double base=static_cast<double>(clip.source_offset);
        const double first=clip.stretch?base+clip.stretch->window_begin:base;
        const double last=clip.stretch?base+clip.stretch->window_end:base+static_cast<double>(clip.length);
        result.push_back({clip.id,clip.track,clip.start,clip.length,first,last,audio_time_ratio(clip),clip.track==active_track});
    }
    return result;
}
std::shared_ptr<const Analysis> Session::find_analysis(const PitchAnalysisKey& key) const{
    return cache_->find(key);
}
void SetInstance::apply(Project& project) const{
    const auto at=std::find_if(project.clips.begin(),project.clips.end(),[&](const auto& c){return c.id==expected_.id;});
    if(at==project.clips.end()||*at!=expected_||at->midi)
        throw std::invalid_argument("MR Pitch target changed; retry edit");
    if(next_&&at->stretch)
        throw std::invalid_argument("Render in Place or reset native Time / Pitch before enabling MR Pitch");
    at->pitch=next_;
}
} // namespace mrs::pitch
