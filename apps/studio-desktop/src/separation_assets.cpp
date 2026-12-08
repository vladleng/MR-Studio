#include <mrs/desktop.hpp>
#include <mrs/sha256.hpp>
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
#include <mrs/pitch_net.hpp>
#endif
#include <algorithm>
#include <stdexcept>

namespace mrs::desktop {
PitchAnalysisKey make_pitch_analysis_key(const std::filesystem::path& path,std::string recipe,std::stop_token stop){
    const auto digest=[](std::string_view value){
        return value.size()==64&&value.find_first_not_of("0123456789abcdef")==std::string_view::npos;
    };
    if(!digest(recipe))throw std::invalid_argument("Invalid MR Pitch analysis recipe digest");
    if(stop.stop_requested())throw std::runtime_error("MR Pitch source identity cancelled");
    const auto before_size=std::filesystem::file_size(path);
    const auto before_time=std::filesystem::last_write_time(path);
    const auto before=audio::inspect_wav(path);
    const auto source_hash=sha256_file(path,stop);
    const auto after=audio::inspect_wav(path);
    const auto after_size=std::filesystem::file_size(path);
    const auto after_time=std::filesystem::last_write_time(path);
    if(before_size!=after_size||before_time!=after_time||before.sample_rate!=after.sample_rate||
       before.channels!=after.channels||before.frame_count!=after.frame_count)
        throw std::runtime_error("MR Pitch source changed while computing analysis identity");
    if(before.sample_rate<8000||before.sample_rate>768000||before.frame_count<=0||
       before.frame_count>max_sample)
        throw std::invalid_argument("Unsupported MR Pitch source WAV geometry");
    return {source_hash,std::move(recipe),before.sample_rate,static_cast<Sample>(before.frame_count)};
}
bool pitch_analysis_source_matches(const std::filesystem::path& path,const PitchAnalysisKey& expected,std::stop_token stop){
    return make_pitch_analysis_key(path,expected.recipe,stop)==expected;
}
std::shared_ptr<const pitch::Analysis> find_current_pitch_analysis(
    const std::shared_ptr<pitch::Session>& session,const PitchInstance& instance,
    const std::filesystem::path& path,std::stop_token stop){
    if(!session)return {};
    const auto current=make_pitch_analysis_key(path,instance.analysis.recipe,stop);
    if(current!=instance.analysis)return {};
    return session->find_analysis(current);
}
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
void Application::prepare_pitch(const Id& id) {
    require_not_playing();
    require_not_recording();
    const auto project = services_.projects->state().project;
    const auto at = std::find_if(project->clips.begin(), project->clips.end(),
        [&](const auto& clip) { return clip.id == id; });
    if (at == project->clips.end() || at->midi)
        throw std::invalid_argument("MR Pitch requires an existing audio clip");

    if (at->stretch)
        throw std::invalid_argument("Render in Place or reset native Time / Pitch before enabling MR Pitch");
    const auto key = make_pitch_analysis_key(pitch_source_file(id), PitchNetProcessor::analysis_recipe());
    std::optional<PitchInstance> next;
    if (at->pitch && at->pitch->analysis == key) next = *at->pitch;
    else next = PitchInstance{key, {}, false}; // Source/recipe changed: never carry stale note edits.
    edit_clip_command(pitch::SetInstance{*at, std::move(next)});
    if (!pitch_processor_) pitch_processor_ = std::make_shared<PitchNetProcessor>();
    stretch_publication_failed_ = true;
    retry_stretch();
}

void Application::set_pitch_instance(const Id& id, std::optional<PitchInstance> next) {
    require_not_playing();
    require_not_recording();
    const auto project = services_.projects->state().project;
    const auto at = std::find_if(project->clips.begin(), project->clips.end(),
        [&](const auto& clip) { return clip.id == id; });
    if (at == project->clips.end() || at->midi)
        throw std::invalid_argument("MR Pitch requires an existing audio clip");
    if (next) {
        if (at->stretch)
            throw std::invalid_argument("Render in Place or reset native Time / Pitch before enabling MR Pitch");
        // A note drag/bypass/reset keeps the immutable analysis identity.
        // The worker revalidates the source before preparing PCM; do not hash a
        // potentially long WAV again on the UI thread after every edit gesture.
        if (!at->pitch || next->analysis != at->pitch->analysis) {
            const auto current = make_pitch_analysis_key(pitch_source_file(id), PitchNetProcessor::analysis_recipe());
            if (next->analysis != current)
                throw std::runtime_error("MR Pitch source or analysis recipe changed; prepare the clip again");
        }
    }
    edit_clip_command(pitch::SetInstance{*at, std::move(next)});
    stretch_publication_failed_ = true;
    retry_stretch();
}

std::shared_ptr<const pitch::Analysis> Application::pitch_analysis(const Id& id) const {
    const auto project = services_.projects->state().project;
    const auto at = std::find_if(project->clips.begin(), project->clips.end(),
        [&](const auto& clip) { return clip.id == id; });
    if (at == project->clips.end() || at->midi || !at->pitch) return {};
    return find_current_pitch_analysis(pitch_session_, *at->pitch, pitch_source_file(id));
}
#endif

std::filesystem::path Application::pitch_source_file(const Id& id) const {
    if(!pitch_session_||pitch_session_->closed())throw std::logic_error("MR Pitch project session is closed");
    const auto project=services_.projects->state().project;
    const auto at=std::find_if(project->clips.begin(),project->clips.end(),[&](const auto& clip){return clip.id==id;});
    if(at==project->clips.end()||at->midi)throw std::invalid_argument("MR Pitch requires an existing audio clip");
    return std::filesystem::absolute(source_file(at->source)).lexically_normal();
}
std::shared_ptr<const audio::AudioData> Application::source_lifetime(const std::string& source) const {
    const auto at=assets_.find(source);return at==assets_.end()?nullptr:at->second.data;
}
std::shared_ptr<void> Application::separation_media_guard() const {
    struct Guard {
        std::vector<std::shared_ptr<void>> separation;
        std::vector<std::shared_ptr<PreparedWavImport>> imports;
    };
    return std::make_shared<Guard>(Guard{separation_media_,import_staging_});
}
std::filesystem::path Application::source_file(const std::string& source) const {
    if(source.empty()||source=="mrs:demo-tone")throw std::invalid_argument("Choose a file-backed audio clip");
    if(const auto found=owned_media_.find(source);found!=owned_media_.end())return found->second;
    auto file=std::filesystem::path(std::u8string(source.begin(),source.end()));
    return file.is_absolute()?file:asset_root_/file;
}
void Application::retain_separation_files(const SeparationResult& result){
    separation_files_.insert_or_assign(result.manifest.source,RetainedSeparation{result.id,result.manifest});
    for(const auto& file:result.stems)separation_files_.insert_or_assign(file.source,RetainedSeparation{result.id,file});
}
void Application::keep_separation(const Clip& expected,SeparationResult result,std::shared_ptr<void> media){
    require_not_recording();
    if(separation_media_.size()>=128)throw std::invalid_argument("Retained separation limit reached (128); reopen the saved project to release Undo media");
    const RegisterSeparation command{expected,result};
    auto candidate=*services_.projects->state().project;command.apply(candidate);candidate.validate();
    // Allocate ownership before publication. Undo/Redo keep the same file keys.
    auto retained=separation_files_;bool holding{};
    const auto revision=services_.projects->state().revision;
    try{separation_media_.push_back(std::move(media));holding=true;retain_separation_files(result);services_.projects->execute(command);}
    catch(...){if(services_.projects->state().revision==revision){if(holding)separation_media_.pop_back();separation_files_=std::move(retained);}throw;}
}
void Application::remove_separation(const Id& id){
    require_not_recording();services_.projects->execute(RemoveSeparation{id});
    // Do not unlink files: audible clips, saved projects and history own references.
}
void Application::place_separation(const SeparationResult& expected,
    std::vector<std::shared_ptr<const audio::AudioData>> prepared){
    require_not_playing();
    const auto project=services_.projects->state().project;
    if(std::find(project->separation_results.begin(),project->separation_results.end(),expected)==project->separation_results.end()||prepared.size()!=expected.stems.size())
        throw std::invalid_argument("Separation result changed; reopen its results");
    std::vector<Id> tracks,clips;std::vector<std::string> cached;
    const auto revision=services_.projects->state().revision;
    try{
        for(std::size_t i=0;i<prepared.size();++i){
            if(!prepared[i]||prepared[i]->sample_rate!=project->sample_rate||prepared[i]->channels!=2||prepared[i]->frames()!=expected.frames)
                throw std::invalid_argument("Prepared separation media has invalid geometry");
            const auto& key=expected.stems[i].source;
            if(!assets_.contains(key)){
                auto data=prepared[i];
                if(data->file){auto copy=*data;auto file=std::make_shared<audio::WavFile>(*data->file);file->path=source_file(key);copy.file=std::move(file);data=std::make_shared<const audio::AudioData>(std::move(copy));}
                cache_asset(key,std::move(data));cached.push_back(key);
            }
            tracks.push_back(new_id());clips.push_back(new_id());
        }
        edit(PlaceSeparation{expected.id,std::move(tracks),std::move(clips)},{},true);
    }catch(...){if(services_.projects->state().revision==revision)for(const auto& key:cached){*assets_.at(key).cancel=true;assets_.erase(key);}throw;}
}
} // namespace mrs::desktop
