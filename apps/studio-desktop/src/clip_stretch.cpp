#include <mrs/desktop.hpp>
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
#include <mrs/pitch_net.hpp>
#include <mrs/library_preview.hpp>
#endif
#include <algorithm>
#include <chrono>
#include <cmath>
#include <set>
#include <stdexcept>
#include <mutex>
#include <thread>
#include <utility>

namespace mrs::desktop {
namespace {
bool processed(const Clip& c) { return c.stretch && !stretch::neutral(c.stretch->parameters); }
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
bool pitch_processed(const Clip& c) {
    return c.pitch&&pitch::has_audio_edits(*c.pitch);
}
std::string pitch_key(const Clip& c, std::uint32_t channels) {
    if (!c.pitch) return {};
    // Equal content can live in independent source files. A virtual PCM
    // overlay must retain the actual source backing this clip, not another
    // file which happens to have the same digest.
    return "mr-pitch:" + PitchNetProcessor::render_cache_key(*c.pitch, channels) + "|" + c.source;
}
std::shared_ptr<const audio::AudioData> open_pitch_source(const std::filesystem::path& path,
    const std::shared_ptr<const audio::AudioData>& asset) {
    // The analysis key hashes the source WAV, including when its ordinary
    // engine asset was preloaded as decoded PCM.
    auto input=audio::open_wav(path,0);
    if(!input.file||input.sample_rate!=asset->sample_rate||input.channels!=asset->channels||
       input.frames()!=asset->frames())
        throw std::runtime_error("PitchNet source geometry changed");
    auto file=std::make_shared<audio::WavFile>(*input.file);
    file->lifetime=asset;
    input.file=std::move(file);
    return std::make_shared<const audio::AudioData>(std::move(input));
}
#endif
}

struct Application::StretchJob {
    std::stop_source stop;
    std::atomic<float> progress{};
    std::atomic<bool> checkingCache{};
    unsigned workers{1};
    std::shared_ptr<IProjectStore> projects;
    std::uint64_t revision{};
    using Entries = std::map<std::string, std::shared_ptr<const audio::StretchCache>>;
    std::future<Entries> result;
};

#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
struct Application::PitchJob {
    std::stop_source stop;
    std::atomic<float> progress{};
    std::shared_ptr<IProjectStore> projects;
    std::stop_token session;
    std::uint64_t revision{};
    using Entries = std::map<std::string, std::shared_ptr<const audio::StretchCache>>;
    std::future<Entries> result;
};
#endif

stretch::Backend Application::clip_stretch_backend(const Clip& c) const {
    for (const auto& t : services_.projects->state().project->tracks)
        if (t.id == c.track) return t.stretch_backend;
    throw std::invalid_argument("Missing clip channel");
}

void Application::set_track_stretch_backend(const Id& id, stretch::Backend backend) {
    require_not_playing();
    edit(SetTrackStretchBackend{id, backend}, {}, true);
    retry_stretch();
}

void Application::set_clip_stretch(const Id& id, stretch::Parameters parameters, bool reset, StretchAnchor anchor) {
    require_not_playing();
    const auto project = services_.projects->state().project;
    const auto clip = std::find_if(project->clips.begin(), project->clips.end(),
        [&](const auto& c) { return c.id == id; });
    if (clip == project->clips.end() || clip->midi) throw std::invalid_argument("Select an audio clip");
    if (!reset && clip->pitch)
        throw std::invalid_argument("Render in Place or remove MR Pitch before applying native Time / Pitch");
    if (!reset && !stretch::neutral(parameters)) {
        const auto source = asset(clip->source);
        if (source->channels > 2 || (source->sample_rate != 44100 && source->sample_rate != 48000 && source->sample_rate != 96000))
            throw std::invalid_argument("Time / pitch supports mono/stereo at 44.1, 48 or 96 kHz");
    }
    edit(SetAudioStretch{id, parameters, reset, anchor}, {}, true);
    retry_stretch();
}

Sample Application::clip_playback_offset(const Clip& c) const {
    return c.stretch ? (processed(c) ? audio_output_offset(c) : c.source_offset + audio_output_offset(c)) : c.source_offset;
}

const audio::Waveform* Application::clip_waveform(const Clip& c) const {
    const auto source = assets_.find(c.source);
    if (source == assets_.end()) return nullptr;
    auto pcm = source->second.data;
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if (pitch_processed(c)) {
        const auto key = pitch_key(c, pcm->channels);
        const auto entry = stretch_cache_.find(key);
        if (entry == stretch_cache_.end()) return nullptr;
        return &entry->second->waveform;
    }
#endif
    if (!processed(c)) return waveform(c.source);
    const auto entry = stretch_cache_.find(audio::stretch_cache_key(*pcm, c, clip_stretch_backend(c)));
    return entry == stretch_cache_.end() ? nullptr : &entry->second->waveform;
}

std::shared_ptr<const audio::AudioData> Application::clip_audio(
    const Clip& c, std::shared_ptr<const audio::AudioData> source) {
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if (pitch_processed(c)) {
        const auto key = pitch_key(c, source->channels);
        const auto entry = stretch_cache_.find(key);
        if (entry == stretch_cache_.end() || !entry->second->source_current()) return nullptr;
        return entry->second->data;
    }
#endif
    if (!processed(c)) return source;
    const auto entry = stretch_cache_.find(audio::stretch_cache_key(*source, c, clip_stretch_backend(c)));
    return entry == stretch_cache_.end() ? nullptr : entry->second->data;
}

Application::StretchStatus Application::stretch_status() const {
    auto result = stretch_status_;
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if (pitch_job_) {
        result.progress = pitch_job_->progress.load();
        result.message = "Preparing PitchNet analysis / PCM";
        return result;
    }
#endif
    if (stretch_job_) {
        result.progress = stretch_job_->progress.load();
        result.message = stretch_job_->checkingCache.load()
            ? "Checking Time / Pitch cache"
            : "Preparing Time / Pitch (" + std::to_string(stretch_job_->workers) + " workers max)";
    }
    return result;
}

void Application::cancel_stretch() {
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if (pitch_job_) {
        pitch_job_->stop.request_stop();
        retired_pitch_.push_back(std::move(pitch_job_));
    }
#endif
    if (stretch_job_) {
        stretch_job_->stop.request_stop();
        retired_stretch_.push_back(std::move(stretch_job_));
    }
    stretch_checked_revision_ = services_.projects->state().revision;
    stretch_status_.busy = false;
    stretch_status_.message = "Time / Pitch cancelled. Apply again to prepare.";
    ++stretch_status_.revision;
}

unsigned Application::stretch_worker_limit(unsigned requested, unsigned hardware) noexcept {
    hardware = std::max(1u, hardware);
    return std::min({requested ? requested : std::min(4u, std::max(1u, hardware / 2)), hardware, 16u});
}

void Application::set_stretch_workers(unsigned workers) {
    if (workers > 16) throw std::invalid_argument("Time / Pitch workers must be Auto or 1–16");
    // A running batch keeps its captured policy; subsequent batches use this.
    stretch_workers_ = workers;
}

#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
std::uint64_t Application::audition_pitch(const std::shared_ptr<pitch::Session>& session,
    const Clip& clip,Sample first,Sample end,std::optional<std::pair<std::size_t,double>> shift,bool afterDrag) {
    require_ai_owner();
    if(workspace_==Workspace::live||!session||session!=pitch_session_||session->closed()||
       !device_config_||audio_name_=="Offline clock (no sound)"||!audio_running()||recording()||
       export_active()||engine_->state().playback==PlaybackState::playing)return 0;
    const auto current=session->find(clip.id);
    if(!current||*current!=clip||!clip.pitch||clip.stretch||first>=end)return 0;
    const auto map=[&](Sample sample) {
        return clip.pitch->bypass?sample:pitch::timing_output_sample(clip.pitch->timing,sample);
    };
    const auto output_first=std::max(clip.source_offset,map(first));
    const auto output_end=std::min(clip.source_offset+clip.length,map(end));
    if(output_first>=output_end)return 0;
    const auto input=assets_.find(clip.source);
    if(input==assets_.end())return 0;
    const auto source=input->second.data;
    const auto ready=clip_audio(clip,source);
    if(!ready)return 0; // Never fall back to dry audio while a correction is pending.
    audio::PreviewRange range{output_first,output_end,[ready](std::stop_token){return ready;}};
    if(shift){
        if(clip.pitch->bypass)return 0;
        const auto analysis=session->find_analysis(clip.pitch->analysis);
        const auto [index,delta]=*shift;
        if(!analysis)return 0;
        const auto notes=pitch::effective_segments(*analysis,*clip.pitch);
        if(index>=notes.size())return 0;
        const auto& note=notes[index];
        if(first<note.begin||end>note.end)
            return 0;
        // The current correction is already present in ready. Apply only
        // the additional drag interval until the model edit is committed.
        range.semitones=delta;
        if(!afterDrag)return engine_->play_editor_preview(std::move(range));
        // Prefer a contiguous voiced run near the middle of the visible note.
        // Fall back to its centre if the analysis has no reliable pitch.
        const auto middle=first+(end-first)/2;
        auto entry=middle;
        const auto skip=std::min<Sample>((end-first)/5,ready->sample_rate*40/1000);
        const auto& frames=analysis->frames;
        auto at=std::lower_bound(frames.begin(),frames.end(),first,
            [](const auto& frame,Sample s){return frame.source_sample<s;});
        Sample run=-1,best=0;
        for(;at!=frames.end()&&at->source_sample<end;++at){
            if(!(at->hz>0.f&&at->confidence>=.5f)){run=-1;continue;}
            if(run<0)run=at->source_sample;
            const auto centre=run+(at->source_sample-run)/2;
            const auto score=at->source_sample-run-std::abs(centre-middle)/2;
            if(score>best){
                best=score;
                // Enter the stable voiced region past the initial attack.
                // Keep the entire remaining note up to the visible clip boundary.
                entry=std::min(centre,run+skip);
            }
        }
        range.first=std::clamp(map(entry),output_first,output_end-1);
    }
    return engine_->play_editor_preview(std::move(range));
}

std::uint64_t Application::audition_pitch_correction(const std::shared_ptr<pitch::Session>& session,
    const pitch::NoteSelection& group,pitch::PitchCorrection correction) {
    require_ai_owner();
    if(workspace_==Workspace::live||!session||session!=pitch_session_||session->closed()||
       !device_config_||audio_name_=="Offline clock (no sound)"||!audio_running()||recording()||
       export_active()||engine_->state().playback==PlaybackState::playing)return 0;
    const auto& clip=group.expected;
    const auto current=session->find(clip.id);
    if(!current||*current!=clip||!clip.pitch||clip.pitch->bypass||!group.analysis||
       group.analysis!=session->find_analysis(clip.pitch->analysis))return 0;
    const auto input=assets_.find(clip.source);
    if(input==assets_.end())return 0;

    Project preview;
    preview.clips.push_back(clip);
    pitch::EditSelectedNotes{{group},std::nullopt,correction}.apply(preview);
    auto instance=std::move(*preview.clips.front().pitch);
    const auto source_first=pitch::timing_source_sample(instance.timing,clip.source_offset);
    const auto source_end=pitch::timing_source_sample(instance.timing,clip.source_offset+clip.length);
    auto first=source_end;
    auto end=source_first;
    const auto notes=pitch::effective_segments(*group.analysis,*clip.pitch);
    for(const auto index:group.notes){
        if(group.effective_segment_indices){
            if(index>=notes.size())return 0;
            first=std::min(first,std::max(source_first,notes[index].begin));
            end=std::max(end,std::min(source_end,notes[index].end));
        }else{
            if(index>=group.analysis->notes.size())return 0;
            const auto& note=group.analysis->notes[index];
            first=std::min(first,std::max(source_first,note.begin));
            end=std::max(end,std::min(source_end,note.end));
        }
    }
    if(instance==*clip.pitch)
        return audition_pitch(session,clip,first,end);
    first=std::max(clip.source_offset,pitch::timing_output_sample(instance.timing,first));
    end=std::min(clip.source_offset+clip.length,pitch::timing_output_sample(instance.timing,end));
    if(first>=end)return 0;

    // The existing editor-preview worker owns temporary synthesis. It never
    // publishes this instance or its PCM to the project or playback graph.
    const auto session_stop=session->stop_token();
    auto prepare=[processor=pitch_processor_,asset=input->second.data,path=pitch_source_file(clip.id),analysis=group.analysis,
                  instance=std::move(instance),session_stop,clipId=clip.id](std::stop_token preview_stop){
        std::stop_source stop;
        std::stop_callback from_preview(preview_stop,[&]{stop.request_stop();});
        std::stop_callback from_session(session_stop,[&]{stop.request_stop();});
        if(stop.stop_requested())return std::shared_ptr<const audio::AudioData>{};
        const auto source=open_pitch_source(path,asset);
        const auto renderer=processor?processor:std::make_shared<PitchNetProcessor>();
        const auto cache=renderer->prepare_cache(source,instance,*analysis,{},stop.get_token(),{},nullptr,
                                                  {session_stop,clipId,true});
        if(!cache&&make_pitch_analysis_key(path,instance.analysis.recipe,stop.get_token())!=instance.analysis)
            throw std::runtime_error("PitchNet source changed; re-analyze the clip");
        return cache?cache->data:source;
    };
    return engine_->play_editor_preview({first,end,std::move(prepare)});
}

void Application::resegment_pitch_note(const std::shared_ptr<pitch::Session>& expected_session,
    const std::vector<Id>& editable_clips,const Clip& expected,
    std::shared_ptr<const pitch::Analysis> analysis,std::size_t index,std::optional<Sample> cut) {
    const pitch::ResegmentNote command{expected,analysis,index,cut};
    edit_pitch_layout(expected_session,editable_clips,expected,analysis,command);
}

void Application::move_pitch_timing(const std::shared_ptr<pitch::Session>& expected_session,
    const std::vector<Id>& editable_clips,const Clip& expected,
    std::shared_ptr<const pitch::Analysis> analysis,std::vector<pitch::TimingBoundary> selection,Sample delta) {
    const pitch::MoveNoteTiming command{expected,analysis,selection,delta};
    try {
        edit_pitch_layout(expected_session,editable_clips,expected,analysis,command);
    } catch (const PitchTimingCapacityError&) {
        if (!std::all_of(selection.begin(),selection.end(),[](auto edge){
            return edge.edge==pitch::TimingEdge::attack;
        })) throw;
        const auto requested=pitch::preview_note_timing(expected,*analysis,selection,delta);
        const auto alternative=pitch::preview_note_timing(expected,*analysis,selection,delta,true);
        if(alternative.delta!=requested.delta||alternative.anchors==requested.anchors)throw;
        const pitch::MoveNoteTiming protected_lead_in{expected,analysis,std::move(selection),delta,true};
        edit_pitch_layout(expected_session,editable_clips,expected,analysis,protected_lead_in);
    }
}

void Application::edit_pitch_layout(const std::shared_ptr<pitch::Session>& expected_session,
    const std::vector<Id>& editable_clips,const Clip& expected,
    const std::shared_ptr<const pitch::Analysis>& analysis,const ICommand& command) {
    require_ai_owner();
    require_not_playing();
    if(export_active())throw std::runtime_error("Finish export or Freeze before editing MR Pitch");
    if(workspace_==Workspace::live||!expected_session||expected_session!=pitch_session_||
       expected_session->closed()||expected_session->project_id()!=services_.projects->state().project->id)
        throw std::invalid_argument("MR Pitch session changed; retry edit");
    if(std::find(editable_clips.begin(),editable_clips.end(),expected.id)==editable_clips.end())
        throw std::invalid_argument("MR Pitch reference is read-only");
    const auto current=expected_session->find(expected.id);
    if(!current||*current!=expected||!expected.pitch||!analysis||
       analysis!=expected_session->find_analysis(expected.pitch->analysis))
        throw std::invalid_argument("MR Pitch selection changed; retry edit");
    const auto before=services_.projects->state().project;
    auto candidate=*before;
    command.apply(candidate);candidate.validate();
    if(candidate==*before)return;
    if(pitch_analysis(expected.id)!=analysis)
        throw std::invalid_argument("MR Pitch source changed; re-analyze the clip");
    const auto changed=std::find_if(candidate.clips.begin(),candidate.clips.end(),
        [&](const Clip& clip){return clip.id==expected.id;});
    if(changed!=candidate.clips.end()&&pitch_processed(*changed)&&!changed->pitch->timing.empty()&&
       changed->pitch->timing!=expected.pitch->timing){
        // A geometrically valid move can still exceed the available voiced
        // material. Prepare the replacement before changing history or the
        // playback graph. The commit reuses these exact samples.
        const auto input=asset(changed->source);
        const auto key=pitch_key(*changed,input->channels);
        const auto cache=stretch_cache_.find(key);
        if(cache==stretch_cache_.end()||!cache->second->source_current()){
            const auto source=open_pitch_source(pitch_source_file(expected.id),input);
            if(!pitch_processor_)pitch_processor_=std::make_shared<PitchNetProcessor>();
            auto prepared=pitch_processor_->prepare_cache(source,*changed->pitch,*analysis,{},
                expected_session->stop_token(),{},nullptr,{expected_session->stop_token(),expected.id});
            if(!prepared||!prepared->source_current())
                throw std::runtime_error("MR Pitch timing PCM is unavailable; the previous timing was kept");
            stretch_cache_.insert_or_assign(key,std::move(prepared));
            stretch_cache_used_[key]=++stretch_cache_clock_;
        }
    }
    edit(command,{},true);
    retry_stretch();
}

void Application::edit_pitch_notes(const std::shared_ptr<pitch::Session>& expected_session,
    const std::vector<Id>& editable_clips,std::vector<pitch::NoteSelection> selection,
    std::optional<double> relative_semitones,std::optional<pitch::PitchCorrection> correction) {
    require_ai_owner();
    require_not_playing();
    if(export_active())throw std::runtime_error("Finish export or Freeze before editing MR Pitch");
    if(workspace_==Workspace::live||!expected_session||expected_session!=pitch_session_||
       expected_session->closed())
        throw std::invalid_argument("MR Pitch session changed; retry edit");
    const auto before=services_.projects->state().project;
    if(before->id!=expected_session->project_id())
        throw std::invalid_argument("MR Pitch project changed; retry edit");
    std::set<std::string> allowed;
    for(const auto& id:editable_clips)allowed.insert(id.value);
    for(const auto& group:selection){
        const auto& clip=group.expected;
        if(!allowed.contains(clip.id.value))
            throw std::invalid_argument("MR Pitch reference is read-only");
        const auto current=expected_session->find(clip.id);
        if(!current||*current!=clip||!clip.pitch||!group.analysis||
           group.analysis!=expected_session->find_analysis(clip.pitch->analysis))
            throw std::invalid_argument("MR Pitch selection changed; retry edit");
    }
    const pitch::EditSelectedNotes command{selection,relative_semitones,correction};
    auto candidate=*before;
    command.apply(candidate);
    candidate.validate();
    if(candidate==*before)return;
    // Reuse the Stage 4 source-identity guard once per distinct source/key,
    // before publishing any change (including a restore with no PCM work).
    // No model inference here; actual synthesis remains in poll_stretch's
    // worker using per-instance render keys.
    std::vector<const pitch::NoteSelection*> verified;
    for(const auto& group:selection){
        if(std::any_of(verified.begin(),verified.end(),[&](const auto* prior){
            return prior->expected.source==group.expected.source&&
                prior->analysis->key==group.analysis->key;
        }))continue;
        if(pitch_analysis(group.expected.id)!=group.analysis)
            throw std::invalid_argument("MR Pitch source changed; re-analyze the clip");
        verified.push_back(&group);
    }
    // Application::edit uses the existing ProjectStore/voice-transition
    // contract; all clips are committed together, never via a loop over
    // set_pitch_instance. The worker publishes the resulting graph when all
    // required caches for the new revision are ready.
    edit(command,{},true);
    retry_stretch();
}
#endif

void Application::retry_stretch() {
    require_not_playing();
    stretch_checked_revision_ = ~std::uint64_t{};
    poll_stretch();
}

bool Application::stretch_ready(bool check_source, const Id* track) {
    for (const auto& c : services_.projects->state().project->clips) {
        if ((track && c.track != *track) || c.midi) continue;
        if (!processed(c)
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
            && !pitch_processed(c)
#endif
            ) continue;
        auto source = asset(c.source);
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
        if (pitch_processed(c)) {
            if (stretch_publication_failed_) return false;
            const auto key = pitch_key(c, source->channels);
            const auto pitchEntry = stretch_cache_.find(key);
            if (pitchEntry == stretch_cache_.end() || !pitchEntry->second->source_current()) return false;
            if (check_source) {
                try {
                    if (!PitchNetProcessor::supports_analysis(c.pitch->analysis.recipe) ||
                        !pitch_analysis_source_matches(pitch_source_file(c.id), c.pitch->analysis)) {
                        stretch_status_.message = "Source WAV or PitchNet recipe changed. Re-analyze the MR Pitch clip.";
                        ++stretch_status_.revision;
                        return false;
                    }
                } catch (const std::exception&) {
                    stretch_status_.message = "Source WAV changed or is unavailable. Re-analyze the MR Pitch clip.";
                    ++stretch_status_.revision;
                    return false;
                }
            }
            continue;
        }
#endif
        if (!processed(c)) continue;
        if (stretch_publication_failed_) return false;
        const auto entry = stretch_cache_.find(audio::stretch_cache_key(*source, c, clip_stretch_backend(c)));
        if (entry == stretch_cache_.end()) return false;
        if (check_source && !entry->second->source_current()) {
            stretch_status_.message = "Source WAV changed. Reopen the project before playback.";
            ++stretch_status_.revision;
            return false;
        }
    }
    return true;
}

bool Application::pitch_export_ready() {
    require_ai_owner();
    require_not_playing();
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    const auto state=services_.projects->state();
    const auto ready=[&]{
        bool has_pitch=false;
        for(const auto& clip:state.project->clips){
            if(clip.midi||!pitch_processed(clip))continue;
            has_pitch=true;
            const auto source=asset(clip.source);
            const auto entry=stretch_cache_.find(pitch_key(clip,source->channels));
            if(entry==stretch_cache_.end()||!entry->second->source_current())return false;
        }
        return !has_pitch||!stretch_publication_failed_;
    };
    if(ready())return true;
    poll_stretch();
    if(ready())return true;
    if(stretch_checked_revision_==state.revision&&!stretch_status_.busy)
        throw std::runtime_error(stretch_status_.message.empty()?
            "MR Pitch export preparation failed":stretch_status_.message);
    return false;
#else
    return true;
#endif
}
void Application::await_pitch_export() {
    // Synchronous API callers use the same worker as the editor. The GUI
    // waits asynchronously in its existing modal progress timer instead.
    // No application event loop or unrelated command processing is pumped.
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::minutes(5);
    while(!pitch_export_ready()){
        if(std::chrono::steady_clock::now()>=deadline)
            throw std::runtime_error("MR Pitch preparation timed out before export");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

bool Application::relocate_pitch_sources(
    const std::map<std::string,std::filesystem::path>& old_paths) {
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    const auto project=services_.projects->state().project;
    std::set<std::string> moved;
    for(const auto& [source,old]:old_paths)
        if(std::filesystem::absolute(source_file(source)).lexically_normal()!=old)
            moved.insert(source);
    if(moved.empty())return false;
    // A worker captured the old source path. Never accept its result after
    // Save As, even if the ProjectStore revision itself did not change.
    if(pitch_job_){
        pitch_job_->stop.request_stop();
        retired_pitch_.push_back(std::move(pitch_job_));
    }
    std::set<std::string> active;
    bool missing=false;
    for(const auto& clip:project->clips){
        if(clip.midi||!pitch_processed(clip))continue;
        const auto key=pitch_key(clip,asset(clip.source)->channels);
        if(!active.insert(key).second)continue;
        auto at=stretch_cache_.find(key);
        if(at==stretch_cache_.end()){missing=true;continue;}
        if(!moved.contains(clip.source))continue;
        try{
            const auto prior=at->second;
            if(!prior->data->file)throw std::runtime_error("Missing regional PCM backing");
            auto input=audio::open_wav(pitch_source_file(clip.id),0);
            const auto fp=audio::fingerprint_stretch_source(input);
            if(!input.file||fp.digest!=clip.pitch->analysis.source_sha256||
                input.frames()!=prior->data->frames()||input.channels!=prior->data->channels||
                input.sample_rate!=prior->data->sample_rate)
                throw std::runtime_error("Relocated MR Pitch source identity mismatch");
            auto original=std::make_shared<const audio::AudioData>(std::move(input));
            auto overlay=std::make_shared<audio::AudioData>(*original);
            auto file=std::make_shared<audio::WavFile>(*original->file);
            file->replacements=prior->data->file->replacements;
            overlay->file=std::move(file);
            overlay->validate();
            at->second=std::make_shared<const audio::StretchCache>(audio::StretchCache{
                std::move(original),std::move(overlay),prior->waveform,prior->bytes,fp.time,fp.bytes});
        }catch(const std::exception&){
            // The archive is already safely saved. Fail closed rather than
            // using a stale backing path; normal preparation can retry later.
            stretch_cache_.erase(at);stretch_cache_used_.erase(key);missing=true;
        }
    }
    // Warm Undo entries may reference the previous media directory. Retire
    // them on relocation; active ready regions above share the same PCM.
    std::erase_if(stretch_cache_,[&](const auto& entry){
        return entry.first.starts_with("mr-pitch:")&&!active.contains(entry.first);
    });
    std::erase_if(stretch_cache_used_,[&](const auto& entry){
        return entry.first.starts_with("mr-pitch:")&&!stretch_cache_.contains(entry.first);
    });
    if(missing)stretch_publication_failed_=true;
    stretch_checked_revision_=~std::uint64_t{};
    return true;
#else
    (void)old_paths;
    return false;
#endif
}

void Application::poll_stretch() {
    std::erase_if(retired_stretch_, [](auto& job) {
        if (job->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        try { (void)job->result.get(); } catch (const std::exception&) {}
        return true;
    });
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    std::erase_if(retired_pitch_, [](auto& job) {
        if (job->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        try { (void)job->result.get(); } catch (const std::exception&) {}
        return true;
    });
#endif

    // A callback may be publishing a coherent transport snapshot. Retry on
    // the next UI poll; do not turn temporary contention into a render error.
    audio::RealtimeState head;
    if (!engine_->try_state(head)) return;
    const auto state = services_.projects->state();

#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if (pitch_job_ && (pitch_job_->projects != services_.projects || pitch_job_->revision != state.revision ||
                       !pitch_session_ || pitch_job_->session.stop_requested() ||
                       pitch_job_->session != pitch_session_->stop_token())) {
        pitch_job_->stop.request_stop();
        retired_pitch_.push_back(std::move(pitch_job_));
        stretch_status_.busy = false;
    }
#endif
    if (stretch_job_ && (stretch_job_->projects != services_.projects || stretch_job_->revision != state.revision)) {
        stretch_job_->stop.request_stop();
        retired_stretch_.push_back(std::move(stretch_job_));
        stretch_status_.busy = false;
    }

#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if (pitch_job_ && pitch_job_->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto job = std::move(pitch_job_);
        stretch_status_.busy = false;
        ++stretch_status_.revision;
        try {
            auto entries = job->result.get();
            for (auto& [key, entry] : entries) {
                stretch_cache_.insert_or_assign(key, std::move(entry));
                stretch_cache_used_[key] = ++stretch_cache_clock_;
            }
            const bool needs_pcm = std::any_of(state.project->clips.begin(), state.project->clips.end(),
                [](const auto& clip) { return !clip.midi && pitch_processed(clip); });
            // Publish the common graph after all independent clip caches are ready.
            if (needs_pcm && !entries.empty()) stretch_publication_failed_ = true;
            stretch_status_.message = needs_pcm ? "MR Pitch PCM ready" : "PitchNet analysis ready";
            stretch_status_.progress = 1.0f;
        } catch (const std::exception& e) {
            const bool needs_pcm = std::any_of(state.project->clips.begin(), state.project->clips.end(),
                [](const auto& clip) { return !clip.midi && pitch_processed(clip); });
            stretch_publication_failed_ = needs_pcm;
            stretch_status_.message = std::string("PitchNet failed: ") + e.what();
            // Do not spin on a deterministic failure (stale source, missing
            // model, invalid edits). A user retry or project edit starts a new job.
            stretch_checked_revision_ = state.revision;
            return;
        }
        // Re-enter to publish the final graph and prepare any independent
        // native Time / Pitch clips. Keep the operation busy until publication.
        stretch_status_.busy = true;
        stretch_checked_revision_ = ~std::uint64_t{};
        return;
    }
#endif

    if (stretch_job_ && stretch_job_->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto job = std::move(stretch_job_);
        stretch_status_.busy = false;
        ++stretch_status_.revision;
        try {
            auto entries = job->result.get();
            for (auto& [key, entry] : entries) stretch_cache_.insert_or_assign(key, std::move(entry));
            // A complete cache is not a complete playback graph. Keep playback
            // blocked until the stopped voice publication succeeds.
            stretch_publication_failed_ = true;
            if (!refresh_clip_audio(*state.project)) rebuild_audio(true);
            stretch_publication_failed_ = false;
            stretch_status_.message = "Time / pitch ready";
            stretch_status_.progress = 1;
        } catch (const std::exception& e) {
            stretch_status_.message = std::string("Time / pitch failed: ") + e.what();
        }
    }

    bool retiring = !retired_stretch_.empty();
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    retiring = retiring || !retired_pitch_.empty();
#endif
    if (retiring && stretch_checked_revision_ != state.revision && !recording() &&
        head.playback != PlaybackState::playing) {
        if (!stretch_status_.busy) {
            stretch_status_.busy = true;
            stretch_status_.message = "Finishing cancelled time / pitch task...";
            ++stretch_status_.revision;
        }
        return;
    }
    if (stretch_job_ || !retired_stretch_.empty() || stretch_checked_revision_ == state.revision ||
        recording() || head.playback == PlaybackState::playing) return;
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if (pitch_job_ || !retired_pitch_.empty()) return;
#endif
    stretch_checked_revision_ = state.revision;

    try {
        const auto cacheRoot = path_.extension() == ".mrsproject" ? path_.parent_path() : std::filesystem::path{};

#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
        // PitchNet is the pitch algorithm. Analysis is shared by the project
        // AnalysisCache; each clip instance gets its own prepared PCM key.
        const bool has_pitch_instances = std::any_of(state.project->clips.begin(), state.project->clips.end(),
            [](const auto& clip) { return !clip.midi && clip.pitch.has_value(); });
        if (has_pitch_instances) {
            if (!pitch_session_ || pitch_session_->closed())
                throw std::runtime_error("MR Pitch project session is unavailable");
            if (!pitch_processor_) pitch_processor_ = std::make_shared<PitchNetProcessor>();
            const auto analysisCache = pitch_session_->cache();
            const auto sessionStop = pitch_session_->stop_token();
            struct PitchRequest {
                std::string render_key;
                std::shared_ptr<const audio::AudioData> source;
                std::filesystem::path source_path;
                Clip clip;
                bool render{};
            };
            std::vector<PitchRequest> pitchRequests;
            std::set<std::string> seen;
            for (const auto& c : state.project->clips) {
                if (c.midi || !c.pitch) continue;
                if (!PitchNetProcessor::supports_analysis(c.pitch->analysis.recipe))
                    throw std::runtime_error("PitchNet recipe changed; prepare the MR Pitch clip again");
                const auto source = asset(c.source);
                const bool need_analysis = !analysisCache->find(c.pitch->analysis);
                if (need_analysis && c.pitch->analysis.recipe != PitchNetProcessor::analysis_recipe())
                    throw std::runtime_error("Saved MR Pitch analysis missing. Select Analyze to update the clip.");
                const bool should_render = pitch_processed(c);
                const auto renderKey = should_render ? pitch_key(c, source->channels) : std::string{};
                bool need_render = false;
                if (should_render) {
                    const auto cached = stretch_cache_.find(renderKey);
                    need_render = cached == stretch_cache_.end() || !cached->second->source_current();
                }
                if (!need_analysis && !need_render) continue;
                const auto requestIdentity = c.pitch->analysis.source_sha256 + "|" +
                    c.pitch->analysis.recipe + "|" + (need_render ? renderKey : std::string("analysis"));
                if (!seen.insert(requestIdentity).second) continue;
                pitchRequests.push_back({renderKey, source, pitch_source_file(c.id), c, need_render});
            }
            if (!pitchRequests.empty()) {
                auto job = std::make_shared<PitchJob>();
                job->session = sessionStop;
                job->projects = services_.projects;
                job->revision = state.revision;
                auto stop = job->stop;
                auto* progress = &job->progress;
                auto processor = pitch_processor_;
                job->result = std::async(std::launch::async,
                    [requests = std::move(pitchRequests), cacheRoot, analysisCache, sessionStop,
                     processor, stop, progress]() mutable {
                        // Propagate close into the active analysis/PSOLA operation, including
                        // the interval before the next control-thread poll.
                        std::stop_callback onClose(sessionStop, [stop]() mutable { stop.request_stop(); });
                        const auto token = stop.get_token();
                        PitchJob::Entries entries;
                        for (std::size_t i = 0; i < requests.size(); ++i) {
                            if (token.stop_requested() || sessionStop.stop_requested())
                                throw std::runtime_error("PitchNet preparation cancelled");
                            const auto& request = requests[i];
                            auto source=open_pitch_source(request.source_path,request.source);
                            auto analysis = analysisCache->find(request.clip.pitch->analysis);
                            const bool needsAnalysis = !analysis;
                            const bool needsRender = request.render && !entries.contains(request.render_key);
                            // With cached analysis and a pending render, prepare_cache validates
                            // the same full file-content key before synthesis and again before
                            // publication. Do not hash the entire file a redundant time here.
                            // Keep explicit validation when no render will perform it.
                            if ((needsAnalysis || !needsRender) &&
                                make_pitch_analysis_key(request.source_path, request.clip.pitch->analysis.recipe, token)
                                    != request.clip.pitch->analysis)
                                throw std::runtime_error("PitchNet source changed; re-analyze the clip");
                            const float analysisFraction = needsAnalysis ? (needsRender ? 0.65f : 1.0f) : 0.0f;
                            if (!analysis) {
                                auto computed = processor->analyze(
                                    source, request.clip.pitch->analysis, token,
                                    [&, i](float value) {
                                        const auto part = std::clamp(value, 0.0f, 1.0f);
                                        progress->store((static_cast<float>(i) + part * analysisFraction) /
                                                        static_cast<float>(requests.size()));
                                    });
                                if (token.stop_requested()) throw std::runtime_error("PitchNet analysis cancelled");
                                analysis = analysisCache->publish(std::move(computed));
                                if (!analysis)
                                    throw std::runtime_error("MR Pitch project session closed before analysis publication");
                            }
                            if (needsRender) {
                                auto entry = processor->prepare_cache(
                                    source, *request.clip.pitch, *analysis, cacheRoot, token,
                                    [&, i](float value) {
                                        const auto part = std::clamp(value, 0.0f, 1.0f);
                                        // A cached analysis consumes no artificial 65% of progress.
                                        progress->store((static_cast<float>(i) + analysisFraction +
                                                        part * (1.0f - analysisFraction)) /
                                                        static_cast<float>(requests.size()));
                                    }, nullptr, {sessionStop, request.clip.id});
                                if (!entry) throw std::runtime_error("PitchNet did not produce the requested PCM cache");
                                entries.emplace(request.render_key, std::move(entry));
                            }
                            if (token.stop_requested() || sessionStop.stop_requested())
                                throw std::runtime_error("PitchNet preparation cancelled");
                            progress->store(static_cast<float>(i + 1) / static_cast<float>(requests.size()));
                        }
                        return entries;
                    });
                pitch_job_ = std::move(job);
                stretch_status_.busy = true;
                stretch_status_.message = "Preparing PitchNet analysis / PCM...";
                ++stretch_status_.revision;
                return;
            }
        }
#endif

        struct Request {
            std::string key;
            std::shared_ptr<const audio::AudioData> source;
            Clip clip;
            stretch::Backend backend;
        };
        std::vector<Request> requests;
        std::set<std::string> needed;
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
        std::set<std::string> neededPitch;
        for (const auto& c : state.project->clips) {
            if (c.midi || !pitch_processed(c)) continue;
            const auto source = asset(c.source);
            neededPitch.insert(pitch_key(c, source->channels));
        }
#endif
        for (const auto& c : state.project->clips) {
            if (c.midi || !processed(c)) continue;
            auto source = asset(c.source);
            const auto backend = clip_stretch_backend(c);
            const auto key = audio::stretch_cache_key(*source, c, backend);
            if (!needed.insert(key).second) continue;
            const auto bytes = static_cast<std::uintmax_t>(audio_output_extent(c)) * source->channels * 4;
            if (bytes > 512ull * 1024 * 1024)
                throw std::invalid_argument("One Time / pitch cache entry exceeds 512 MiB; split the source region");
            if (!stretch_cache_.contains(key)) requests.push_back({key, source, c, backend});
        }

#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
        const bool has_native_stretch = !needed.empty();
        needed.insert(neededPitch.begin(), neededPitch.end());
#endif

        // Active entries must remain available for playback, regardless of the
        // total streamed PCM size. Limit only unused/warm Undo entries.
        const auto tick = ++stretch_cache_clock_;
        std::erase_if(stretch_cache_used_, [&](const auto& item) {
            return !needed.contains(item.first) && !stretch_cache_.contains(item.first);
        });
        for (const auto& key : needed) stretch_cache_used_[key] = tick;
        std::uintmax_t warmBytes{};
        std::size_t warmCount{};
        for (const auto& [key, entry] : stretch_cache_) if (!needed.contains(key)) {
            warmBytes += entry->bytes;
            ++warmCount;
        }
        while (warmBytes > 512ull * 1024 * 1024 || warmCount > 64) {
            auto victim = stretch_cache_.end();
            for (auto it = stretch_cache_.begin(); it != stretch_cache_.end(); ++it)
                if (!needed.contains(it->first) &&
                    (victim == stretch_cache_.end() ||
                     stretch_cache_used_[it->first] < stretch_cache_used_[victim->first]))
                    victim = it;
            if (victim == stretch_cache_.end()) break;
            warmBytes -= victim->second->bytes;
            --warmCount;
            stretch_cache_used_.erase(victim->first);
            stretch_cache_.erase(victim);
        }

        if (requests.empty()) {
            if (stretch_publication_failed_) {
                if (!refresh_clip_audio(*state.project)) rebuild_audio(true);
                stretch_publication_failed_ = false;
            }
            const auto message =
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
                !has_native_stretch && !neededPitch.empty() ? std::string{"MR Pitch ready"} :
#endif
                (needed.empty() ? (stretch_status_.message.empty() ? std::string{} : std::string{"Time / pitch inactive"})
                                : std::string{"Time / pitch ready"});
            if (stretch_status_.busy || stretch_status_.message != message) {
                stretch_status_.message = message;
                ++stretch_status_.revision;
            }
            stretch_status_.busy = false;
            stretch_status_.progress = 1;
            return;
        }

        auto job = std::make_shared<StretchJob>();
        job->projects = services_.projects;
        job->revision = state.revision;
        auto stop = job->stop;
        auto* progress = &job->progress;
        auto* checking = &job->checkingCache;
        const auto workers = std::min<unsigned>(
            stretch_worker_limit(stretch_workers_, std::thread::hardware_concurrency()),
            static_cast<unsigned>(requests.size()));
        job->workers = workers;
        checking->store(!cacheRoot.empty());
        job->result = std::async(std::launch::async,
            [requests = std::move(requests), cacheRoot, stop, progress, checking, workers]() mutable {
                const auto token = stop.get_token();
                StretchJob::Entries entries;
                // Fingerprints are immutable before workers start. Identical
                // content with different source instances may address one disk
                // cache file; serialize that rare group to avoid competing writes.
                std::map<const audio::AudioData*, audio::StretchSourceFingerprint> fingerprints;
                std::map<std::string, unsigned> digestCounts;
                if (!cacheRoot.empty()) for (const auto& r : requests) {
                    if (fingerprints.contains(r.source.get())) continue;
                    auto fp = audio::fingerprint_stretch_source(*r.source, token);
                    ++digestCounts[fp.digest];
                    fingerprints.emplace(r.source.get(), std::move(fp));
                }
                std::map<std::string, std::mutex> duplicateLocks;
                for (const auto& [digest, count] : digestCounts)
                    if (count > 1) duplicateLocks.try_emplace(digest);
                std::vector<std::size_t> parallel, drums;
                for (std::size_t i = 0; i < requests.size(); ++i)
                    (requests[i].backend == stretch::Backend::drums ? drums : parallel).push_back(i);
                std::stable_sort(parallel.begin(), parallel.end(), [&](auto a, auto b) {
                    return audio_output_extent(requests[a].clip) > audio_output_extent(requests[b].clip);
                });
                std::vector<std::shared_ptr<const audio::StretchCache>> results(requests.size());
                std::vector<float> fractions(requests.size());
                std::mutex reportMutex, errorMutex;
                std::exception_ptr error;
                bool rendering = cacheRoot.empty();
                auto execute = [&](std::size_t i) {
                    if (token.stop_requested()) return;
                    const auto& r = requests[i];
                    const audio::StretchSourceFingerprint* fp = nullptr;
                    std::unique_lock<std::mutex> sameContent;
                    if (!cacheRoot.empty()) {
                        fp = &std::as_const(fingerprints).at(r.source.get());
                        if (auto lock = duplicateLocks.find(fp->digest); lock != duplicateLocks.end())
                            sameContent = std::unique_lock<std::mutex>(lock->second);
                    }
                    if (token.stop_requested()) return;
                    results[i] = audio::prepare_stretch_cache(r.source, r.clip, token, [&, i](float value) {
                        std::lock_guard guard(reportMutex);
                        if (value < 1) rendering = true;
                        checking->store(!rendering);
                        fractions[i] = std::max(fractions[i], value);
                        double total{};
                        for (float fraction : fractions) total += fraction;
                        progress->store(static_cast<float>(total / fractions.size()));
                    }, r.backend, cacheRoot, fp);
                };
                auto fail = [&] {
                    { std::lock_guard guard(errorMutex); if (!error) error = std::current_exception(); }
                    stop.request_stop();
                };
                std::atomic<std::size_t> next{};
                auto run = [&] {
                    try {
                        while (!token.stop_requested()) {
                            const auto at = next.fetch_add(1);
                            if (at >= parallel.size()) return;
                            execute(parallel[at]);
                        }
                    } catch (...) { fail(); }
                };
                {
                    // The coordinator participates; jthread scope joins every
                    // child before result publication or exception propagation.
                    std::vector<std::jthread> pool;
                    const auto count = std::min<std::size_t>(workers, parallel.size());
                    try {
                        for (std::size_t i = 1; i < count; ++i) pool.emplace_back(run);
                        if (count) run();
                    } catch (...) { fail(); }
                }
                if (error) std::rethrow_exception(error);
                // Drums uses large whole-source arrays: keep its existing
                // sequential memory footprint, after all Signalsmith work joins.
                for (auto i : drums) { if (token.stop_requested()) break; execute(i); }
                if (token.stop_requested()) throw std::runtime_error("Time / pitch preparation cancelled");
                for (std::size_t i = 0; i < requests.size(); ++i) {
                    if (!results[i]) throw std::runtime_error("Missing Time / pitch worker result");
                    entries.emplace(requests[i].key, std::move(results[i]));
                }
                return entries;
            });
        stretch_job_ = std::move(job);
        stretch_status_.busy = true;
        stretch_status_.message = "Preparing time / pitch...";
        ++stretch_status_.revision;
    } catch (const std::exception& e) {
        stretch_status_.message = std::string("Time / pitch failed: ") + e.what();
        stretch_status_.busy = false;
        ++stretch_status_.revision;
    }
}

void Application::stop_stretch() {
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if (pitch_job_) pitch_job_->stop.request_stop();
    for (auto& job : retired_pitch_) job->stop.request_stop();
#endif
    if (stretch_job_) stretch_job_->stop.request_stop();
    for (auto& job : retired_stretch_) job->stop.request_stop();
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if (pitch_job_ && pitch_job_->result.valid()) pitch_job_->result.wait();
    for (auto& job : retired_pitch_) if (job->result.valid()) job->result.wait();
#endif
    if (stretch_job_ && stretch_job_->result.valid()) stretch_job_->result.wait();
    for (auto& job : retired_stretch_) if (job->result.valid()) job->result.wait();
    stretch_job_.reset();
    retired_stretch_.clear();
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    pitch_job_.reset();
    retired_pitch_.clear();
#endif
    stretch_cache_.clear();
    stretch_cache_used_.clear();
    stretch_checked_revision_ = ~std::uint64_t{};
    stretch_status_ = {};
    stretch_publication_failed_ = false;
}

} // namespace mrs::desktop
