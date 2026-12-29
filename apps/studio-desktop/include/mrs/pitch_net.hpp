#pragma once

#include <mrs/audio.hpp>
#include <mrs/pitch.hpp>
#include <mrs/stretch_cache.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <stop_token>
#include <stdexcept>
#include <string>

namespace mrs::desktop {

// Adapter over the pinned PitchNet algorithms. Model inference and PSOLA are
// worker-only; the audio callback only ever sees the prepared AudioData.
// Transient owner of incremental PCM. The session token distinguishes even
// two opens of the same project. Never serialized or hashed into project data.
struct PitchRenderScope {
    std::stop_token session;
    Id clip;
    bool preview{};
    bool operator==(const PitchRenderScope&) const = default;
};

struct PitchRenderStats {
    Sample source_frames{}, synthesized_frames{}, reused_frames{};
    std::size_t synthesized_regions{}, reused_regions{};
    bool cache_hit{};
    // Worker-side timings, populated only for diagnostic callers. PCM build
    // includes source reads/copies and regional synthesis; sub-times overlap it.
    double fingerprint_ms{}, pcm_build_ms{}, source_copy_ms{}, region_render_ms{};
    double wav_write_ms{}, cache_load_ms{};
    Sample wav_frames_written{};
    std::size_t fingerprint_checks{};
    bool waveform_from_prepared_pcm{};
    bool regional_waveform_update{};
    std::size_t shared_regions{};
};

struct PitchTimingCapacityError : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};

struct PitchNetShapeCurve {
    int hop{};
    std::vector<float> semitones, target_midi; // NaN target at an unvoiced frame.
};

class PitchNetProcessor {
public:
    explicit PitchNetProcessor(std::filesystem::path models_directory = {});
    ~PitchNetProcessor();
    PitchNetProcessor(const PitchNetProcessor&) = delete;
    PitchNetProcessor& operator=(const PitchNetProcessor&) = delete;

    // The target and contour edits of the exact grid used by PSOLA, including
    // modulation and local overrides. No model or audio data is needed.
    static PitchNetShapeCurve shape_curve(const pitch::Analysis&, const PitchInstance&);
    static std::string analysis_recipe();
    static bool supports_analysis(const std::string& recipe);
    static std::string render_cache_key(const PitchInstance&, std::uint32_t channels);

    pitch::Analysis analyze(
        const std::shared_ptr<const audio::AudioData>& source,
        const PitchAnalysisKey& key,
        std::stop_token stop = {},
        std::function<void(float)> progress = {});

    std::shared_ptr<const audio::StretchCache> prepare_cache(
        std::shared_ptr<const audio::AudioData> source,
        const PitchInstance& instance,
        const pitch::Analysis& analysis,
        const std::filesystem::path& project_root = {},
        std::stop_token stop = {},
        std::function<void(float)> progress = {},
        PitchRenderStats* stats = nullptr,
        PitchRenderScope scope = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mrs::desktop
