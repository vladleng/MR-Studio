#include <mrs/desktop.hpp>
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
#include <mrs/pitch_net.hpp>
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
    return c.pitch && !c.pitch->bypass &&
        std::any_of(c.pitch->edits.begin(), c.pitch->edits.end(),
            [](const auto& edit) { return std::abs(edit.semitones) > 1.0e-9; });
}
std::string pitch_key(const Clip& c, std::uint32_t channels) {
    if (!c.pitch) return {};
    return "mr-pitch:" + PitchNetProcessor::render_cache_key(*c.pitch, channels);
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
    std::uint64_t revision{};
    using Entries = std::map<std::string, std::shared_ptr<const audio::StretchCache>>;
    std::future<Entries> result;
};
struct Application::PitchSetupJob {
    std::stop_source stop;
    std::atomic<float> progress{};
    std::shared_ptr<IProjectStore> projects;
    Clip expected;
    std::future<PitchAnalysisKey> result;
};
#endif

#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
PitchAnalysisKey make_pitch_analysis_key(const std::filesystem::path& path,
                                         std::string recipe,
                                         std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("MR Pitch source check cancelled");
    if (recipe != PitchNetProcessor::analysis_recipe())
        throw std::invalid_argument("PitchNet analysis recipe mismatch");
    auto source = audio::open_wav(path);
    const auto fingerprint = audio::fingerprint_stretch_source(source, stop);
    if (stop.stop_requested()) throw std::runtime_error("MR Pitch source check cancelled");
    return {fingerprint.digest, std::move(recipe), source.sample_rate, source.frames()};
}
bool pitch_analysis_source_matches(const std::filesystem::path& path,
                                   const PitchAnalysisKey& expected,
                                   std::stop_token stop) {
    try {
        return make_pitch_analysis_key(path, expected.recipe, stop) == expected;
    } catch (const std::exception&) {
        return false;
    }
}
std::shared_ptr<const pitch::Analysis> find_current_pitch_analysis(
    const std::shared_ptr<pitch::Session>& session,
    const PitchInstance& instance,
    const std::filesystem::path& path,
    std::stop_token stop) {
    if (!session || session->closed() || stop.stop_requested()) return {};
    if (!pitch_analysis_source_matches(path, instance.analysis, stop)) return {};
    return session->find_analysis(instance.analysis);
}
#endif

#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
std::filesystem::path Application::pitch_source_file(const Id& id) const {
    const auto project = services_.projects->state().project;
    const auto clip = std::find_if(project->clips.begin(), project->clips.end(),
        [&](const auto& value) { return value.id == id; });
    if (clip == project->clips.end() || clip->midi)
        throw std::invalid_argument("Select an audio clip for MR Pitch");
    if (clip->source.empty() || clip->source == "mrs:demo-tone")
        throw std::invalid_argument("MR Pitch requires a file-backed audio source");
    auto path = std::filesystem::path(std::u8string(clip->source.begin(), clip->source.end()));
    if (const auto owned = owned_media_.find(clip->source); owned != owned_media_.end())
        path = owned->second;
    else if (path.is_relative())
        path = asset_root_ / path;
    return path;
}

void Application::prepare_pitch(const Id& id) {
    require_not_playing();
    const auto project = services_.projects->state().project;
    const auto clip = std::find_if(project->clips.begin(), project->clips.end(),
        [&](const auto& value) { return value.id == id; });
    if (clip == project->clips.end() || clip->midi)
        throw std::invalid_argument("Select an audio clip for MR Pitch");

    if (pitch_setup_job_) {
        if (pitch_setup_job_->expected.id == id &&
            pitch_setup_job_->expected.source == clip->source &&
            pitch_setup_job_->expected.pitch == clip->pitch)
            return;
        pitch_setup_job_->stop.request_stop();
        retired_pitch_setup_.push_back(std::move(pitch_setup_job_));
    }

    auto job = std::make_shared<PitchSetupJob>();
    job->projects = services_.projects;
    job->expected = *clip;
    const auto source = pitch_source_file(id);
    const auto recipe = PitchNetProcessor::analysis_recipe();
    auto stop = job->stop;
    auto* progress = &job->progress;
    job->result = std::async(std::launch::async, [source, recipe, stop, progress] {
        progress->store(0.05f);
        auto key = make_pitch_analysis_key(source, recipe, stop);
        progress->store(1.0f);
        return key;
    });
    pitch_setup_job_ = std::move(job);
    stretch_status_.busy = true;
    stretch_status_.progress = 0.0f;
    stretch_status_.message = "Checking MR Pitch source...";
    ++stretch_status_.revision;
}

void Application::set_pitch_instance(const Id& id, std::optional<PitchInstance> instance) {
    require_not_playing();
    const auto project = services_.projects->state().project;
    const auto clip = std::find_if(project->clips.begin(), project->clips.end(),
        [&](const auto& value) { return value.id == id; });
    if (clip == project->clips.end() || clip->midi)
        throw std::invalid_argument("Select an audio clip for MR Pitch");
    if (instance) {
        if (!clip->pitch || instance->analysis != clip->pitch->analysis)
            throw std::invalid_argument("MR Pitch analysis identity changed; analyze the clip again");
        if (instance->edits.size() > max_pitch_notes_per_clip)
            throw std::invalid_argument("Too many MR Pitch note edits");
    }
    edit(pitch::SetInstance{*clip, std::move(instance)}, {}, true);
    retry_stretch();
}

std::shared_ptr<const pitch::Analysis> Application::pitch_analysis(const Id& id) const {
    const auto session = pitch_session_;
    if (!session || session->closed()) return {};
    const auto clip = session->find(id);
    if (!clip || !clip->pitch) return {};
    try {
        return find_current_pitch_analysis(session, *clip->pitch, pitch_source_file(id), session->stop_token());
    } catch (const std::exception&) {
        return {};
    }
}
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
    if (pitch_setup_job_) {
        result.busy = true;
        result.progress = pitch_setup_job_->progress.load();
        result.message = "Checking MR Pitch source";
        return result;
    }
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
    if (pitch_setup_job_) {
        pitch_setup_job_->stop.request_stop();
        retired_pitch_setup_.push_back(std::move(pitch_setup_job_));
    }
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
                    if (c.pitch->analysis.recipe != PitchNetProcessor::analysis_recipe() ||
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
    std::erase_if(retired_pitch_setup_, [](auto& job) {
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
    if (pitch_setup_job_) {
        const auto current = std::find_if(state.project->clips.begin(), state.project->clips.end(),
            [&](const auto& clip) { return clip.id == pitch_setup_job_->expected.id; });
        if (pitch_setup_job_->projects != services_.projects || current == state.project->clips.end() ||
            current->source != pitch_setup_job_->expected.source || current->midi ||
            current->pitch != pitch_setup_job_->expected.pitch) {
            pitch_setup_job_->stop.request_stop();
            retired_pitch_setup_.push_back(std::move(pitch_setup_job_));
        } else if (pitch_setup_job_->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            auto job = std::move(pitch_setup_job_);
            try {
                const auto key = job->result.get();
                const auto latest = services_.projects->state().project;
                const auto clip = std::find_if(latest->clips.begin(), latest->clips.end(),
                    [&](const auto& value) { return value.id == job->expected.id; });
                if (clip == latest->clips.end() || clip->midi || clip->source != job->expected.source ||
                    clip->pitch != job->expected.pitch)
                    throw std::runtime_error("MR Pitch target changed during source check; analyze again");
                if (!clip->pitch || clip->pitch->analysis != key) {
                    if (clip->pitch && !clip->pitch->edits.empty())
                        throw std::runtime_error("Source audio changed. Reset existing MR Pitch edits before re-analysis.");
                    PitchInstance instance;
                    instance.analysis = key;
                    edit(pitch::SetInstance{*clip, std::move(instance)}, {}, true);
                    stretch_checked_revision_ = ~std::uint64_t{};
                    stretch_status_.busy = true;
                    stretch_status_.progress = 0.0f;
                    stretch_status_.message = "Starting MR Pitch analysis...";
                    ++stretch_status_.revision;
                    return;
                }
                stretch_checked_revision_ = ~std::uint64_t{};
                stretch_status_.busy = false;
                stretch_status_.progress = 0.0f;
                stretch_status_.message = "MR Pitch analysis queued";
                ++stretch_status_.revision;
            } catch (const std::exception& e) {
                stretch_status_.busy = false;
                stretch_status_.message = std::string("MR Pitch source check failed: ") + e.what();
                stretch_checked_revision_ = services_.projects->state().revision;
                ++stretch_status_.revision;
                return;
            }
        } else {
            return;
        }
    }
    if (pitch_job_ && (pitch_job_->projects != services_.projects || pitch_job_->revision != state.revision)) {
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
                if (c.pitch->analysis.recipe != PitchNetProcessor::analysis_recipe())
                    throw std::runtime_error("PitchNet recipe changed; prepare the MR Pitch clip again");
                const auto source = asset(c.source);
                const bool need_analysis = !analysisCache->find(c.pitch->analysis);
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
                job->projects = services_.projects;
                job->revision = state.revision;
                auto stop = job->stop;
                auto* progress = &job->progress;
                auto processor = pitch_processor_;
                job->result = std::async(std::launch::async,
                    [requests = std::move(pitchRequests), cacheRoot, analysisCache, sessionStop,
                     processor, stop, progress]() mutable {
                        const auto token = stop.get_token();
                        PitchJob::Entries entries;
                        for (std::size_t i = 0; i < requests.size(); ++i) {
                            if (token.stop_requested() || sessionStop.stop_requested())
                                throw std::runtime_error("PitchNet preparation cancelled");
                            const auto& request = requests[i];
                            // Even preloaded assets have a file-content analysis identity.
                            // Open the immutable file-backed geometry on this worker; keep
                            // the original asset alive for its backing-file lifetime.
                            auto input = audio::open_wav(request.source_path, 0);
                            if (input.sample_rate != request.source->sample_rate ||
                                input.channels != request.source->channels ||
                                input.frames() != request.source->frames())
                                throw std::runtime_error("PitchNet source geometry changed");
                            if (input.file) {
                                auto file = std::make_shared<audio::WavFile>(*input.file);
                                file->lifetime = request.source;
                                input.file = std::move(file);
                            }
                            auto source = std::make_shared<const audio::AudioData>(std::move(input));
                            if (make_pitch_analysis_key(request.source_path, request.clip.pitch->analysis.recipe, token)
                                != request.clip.pitch->analysis)
                                throw std::runtime_error("PitchNet source changed; re-analyze the clip");
                            auto analysis = analysisCache->find(request.clip.pitch->analysis);
                            if (!analysis) {
                                analysis = analysisCache->publish(processor->analyze(
                                    source, request.clip.pitch->analysis, token,
                                    [&, i](float value) {
                                        const auto part = std::clamp(value, 0.0f, 1.0f);
                                        progress->store((static_cast<float>(i) + part * 0.65f) /
                                                        static_cast<float>(requests.size()));
                                    }));
                                if (!analysis)
                                    throw std::runtime_error("MR Pitch project session closed before analysis publication");
                            }
                            if (request.render && !entries.contains(request.render_key)) {
                                auto entry = processor->prepare_cache(
                                    source, *request.clip.pitch, *analysis, cacheRoot, token,
                                    [&, i](float value) {
                                        const auto part = std::clamp(value, 0.0f, 1.0f);
                                        progress->store((static_cast<float>(i) + 0.65f + part * 0.35f) /
                                                        static_cast<float>(requests.size()));
                                    });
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
    if (pitch_setup_job_) pitch_setup_job_->stop.request_stop();
    for (auto& job : retired_pitch_setup_) job->stop.request_stop();
    if (pitch_job_) pitch_job_->stop.request_stop();
    for (auto& job : retired_pitch_) job->stop.request_stop();
#endif
    if (stretch_job_) stretch_job_->stop.request_stop();
    for (auto& job : retired_stretch_) job->stop.request_stop();
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    if (pitch_setup_job_ && pitch_setup_job_->result.valid()) pitch_setup_job_->result.wait();
    for (auto& job : retired_pitch_setup_) if (job->result.valid()) job->result.wait();
    if (pitch_job_ && pitch_job_->result.valid()) pitch_job_->result.wait();
    for (auto& job : retired_pitch_) if (job->result.valid()) job->result.wait();
#endif
    if (stretch_job_ && stretch_job_->result.valid()) stretch_job_->result.wait();
    for (auto& job : retired_stretch_) if (job->result.valid()) job->result.wait();
    stretch_job_.reset();
    retired_stretch_.clear();
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    pitch_setup_job_.reset();
    retired_pitch_setup_.clear();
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
