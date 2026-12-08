#include <mrs/pitch_net.hpp>
#include <mrs/sha256.hpp>
#include <mrs/wav_resample.hpp>

#include <Audio/SwiftF0PitchDetector.h>
#include <Audio/GAMEDetector.h>
#include <mrs_pitchnet_note_edges.hpp>
#include <Utils/AudioResampler.h>
#include <Audio/Synthesis/PsolaSynthesizer.h>
#include <JuceHeader.h>

#include <algorithm>
#include <atomic>
#include <span>
#include <string_view>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <locale>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace mrs::desktop {
namespace {
constexpr std::string_view pitchnet_commit = "bf41c3b81a2b7abd74813a0638db26d22682ac6c";
constexpr std::string_view psola_revision = "pitchnet-psola-v1";
constexpr std::uint32_t swift_sample_rate = 16000;
constexpr int swift_hop_size = 256;
constexpr int game_sample_rate = 44100;
constexpr int game_hop_size = 512;
constexpr int psola_hop_size = 512;
constexpr float swift_confidence_threshold = 0.5f;
constexpr std::uintmax_t max_cache_bytes = 512ull * 1024 * 1024;
constexpr std::uintmax_t max_working_bytes = 512ull * 1024 * 1024;

bool has_effective_edits(const PitchInstance& instance) {
    return !instance.bypass && std::any_of(instance.edits.begin(), instance.edits.end(),
        [](const auto& edit) { return std::abs(edit.semitones) > 1.0e-9; });
}

void validate_source(const audio::AudioData& source) {
    source.validate();
    if (source.channels < 1 || source.channels > 2)
        throw std::invalid_argument("PitchNet supports mono or stereo source audio");
    if (source.sample_rate != 44100 && source.sample_rate != 48000 && source.sample_rate != 96000)
        throw std::invalid_argument("PitchNet supports 44.1, 48 or 96 kHz source audio");
    if (source.frames() == 0 || source.frames() > static_cast<Sample>(std::numeric_limits<int>::max()))
        throw std::invalid_argument("PitchNet source duration is outside the supported range");
    const auto working = static_cast<std::uintmax_t>(source.frames()) *
        sizeof(float) * static_cast<std::uintmax_t>(source.channels + 3);
    if (working > max_working_bytes)
        throw std::invalid_argument("PitchNet source exceeds the 512 MiB working-memory limit; split the source first");
}

void validate_key(const audio::AudioData& source, const PitchAnalysisKey& key,
                  const audio::StretchSourceFingerprint& fingerprint) {
    if (key.source_sha256 != fingerprint.digest ||
        key.sample_rate != source.sample_rate ||
        key.source_frames != source.frames())
        throw std::runtime_error("PitchNet source changed; re-analyze the clip before rendering");
}

std::vector<float> read_mono(const audio::AudioData& source, std::stop_token stop) {
    const auto frames = static_cast<std::size_t>(source.frames());
    std::vector<float> mono(frames);
    std::vector<float> block(static_cast<std::size_t>(4096) * source.channels);
    for (Sample first = 0; first < source.frames();) {
        if (stop.stop_requested()) throw std::runtime_error("PitchNet analysis cancelled");
        const auto count = std::min<Sample>(4096, source.frames() - first);
        auto chunk = std::span<float>(block).first(static_cast<std::size_t>(count) * source.channels);
        if (source.file) source.file->read(first, chunk);
        else std::copy_n(source.samples.begin() + static_cast<std::ptrdiff_t>(first * source.channels),
                         chunk.size(), chunk.begin());
        for (Sample i = 0; i < count; ++i) {
            float sum{};
            for (std::uint32_t channel = 0; channel < source.channels; ++channel)
                sum += chunk[static_cast<std::size_t>(i) * source.channels + channel];
            mono[static_cast<std::size_t>(first + i)] = sum / static_cast<float>(source.channels);
        }
        first += count;
    }
    return mono;
}

std::vector<float> read_channel(const audio::AudioData& source, std::uint32_t channel,
                                std::stop_token stop) {
    std::vector<float> samples(static_cast<std::size_t>(source.frames()));
    std::vector<float> block(static_cast<std::size_t>(4096) * source.channels);
    for (Sample first = 0; first < source.frames();) {
        if (stop.stop_requested()) throw std::runtime_error("PitchNet render cancelled");
        const auto count = std::min<Sample>(4096, source.frames() - first);
        auto chunk = std::span<float>(block).first(static_cast<std::size_t>(count) * source.channels);
        if (source.file) source.file->read(first, chunk);
        else std::copy_n(source.samples.begin() + static_cast<std::ptrdiff_t>(first * source.channels),
                         chunk.size(), chunk.begin());
        for (Sample i = 0; i < count; ++i)
            samples[static_cast<std::size_t>(first + i)] =
                chunk[static_cast<std::size_t>(i) * source.channels + channel];
        first += count;
    }
    return samples;
}

juce::String juce_path(const std::filesystem::path& path) {
    const auto utf8 = path.u8string();
    return juce::String::fromUTF8(reinterpret_cast<const char*>(utf8.data()),
                                  static_cast<int>(utf8.size()));
}

std::filesystem::path default_model_directory() {
#ifdef _WIN32
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size())
        throw std::runtime_error("Cannot locate MR Studio executable for PitchNet models");
    path.resize(length);
    return std::filesystem::path(path).parent_path() / "PitchNet" / "models";
#else
    return std::filesystem::current_path() / "PitchNet" / "models";
#endif
}

bool plain_path(const std::filesystem::path& path) {
    const auto status = std::filesystem::symlink_status(path);
    if (std::filesystem::is_symlink(status)) return false;
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
#endif
    return true;
}

std::filesystem::path pitch_cache_directory(const std::filesystem::path& root) {
    auto path = std::filesystem::canonical(root);
    for (const auto* name : {"Cache", "TimePitch"}) {
        path /= name;
        if (!plain_path(path)) throw std::runtime_error("PitchNet cache directory must not be a link");
        std::filesystem::create_directory(path);
        if (!plain_path(path) || !std::filesystem::is_directory(path))
            throw std::runtime_error("Invalid PitchNet cache directory");
    }
    return path;
}

// Adapt the pinned PitchNet EditorController::segmentIntoNotesImpl note-edge
// path to MR Studio's sample coordinates. Use the actual upstream DSP/helpers,
// not a new segmentation heuristic. All work happens on the analysis worker.
void refine_game_notes(std::vector<GAMEDetector::NoteEvent>& notes,
                       const std::vector<GAMEDetector::ChunkRange>& chunks,
                       const std::vector<float>& mono,
                       const std::vector<float>& f0,
                       int sample_rate, std::stop_token stop) {
    if (notes.empty() || f0.empty()) return;
    if (stop.stop_requested()) throw std::runtime_error("PitchNet analysis cancelled");
    const float* waveform = mono.data();
    int samples = static_cast<int>(mono.size());
    juce::AudioBuffer<float> resampled;
    if (sample_rate != game_sample_rate) {
        // Upstream's note-edge analysis runs on the 44.1 kHz / 512-hop grid.
        // Resample only the mask input, not the source PCM or render geometry.
        juce::AudioBuffer<float> input(1, samples);
        input.copyFrom(0, 0, waveform, samples);
        resampled = AudioResampler::resample(input, sample_rate, game_sample_rate);
        samples = resampled.getNumSamples();
        if (samples <= 0) throw std::runtime_error("PitchNet note-edge resampling failed");
        waveform = resampled.getReadPointer(0);
    }
    // Same centered mel frame count and nearest-neighbour U/V mapping as
    // PitchNet EditorController::analyzeAudioImpl. F0 octave repair does not
    // change the positive/zero voicing decision used for note edges.
    const int frames = samples / game_hop_size + 1;
    std::vector<bool> voiced(static_cast<std::size_t>(frames), false);
    std::vector<bool> vad(static_cast<std::size_t>(frames), false);
    for (int i = 0; i < frames; ++i) {
        if ((i & 255) == 0 && stop.stop_requested())
            throw std::runtime_error("PitchNet analysis cancelled");
        const auto nearest = std::min<std::size_t>(f0.size() - 1,
            static_cast<std::size_t>(std::llround(
                static_cast<double>(i) * game_hop_size / game_sample_rate /
                SwiftF0PitchDetector::FRAME_TIME)));
        voiced[static_cast<std::size_t>(i)] = f0[nearest] > 0.0f;
        const int first = i * game_hop_size;
        const int end = first + std::min(game_hop_size, samples - first);
        if (end > first) {
            float sum{};
            for (int j = first; j < end; ++j) sum += waveform[j] * waveform[j];
            vad[static_cast<std::size_t>(i)] = std::sqrt(sum / static_cast<float>(end - first)) > 0.008f;
        }
    }
    const auto labels = breathsibilance::detect(waveform, samples, game_sample_rate,
                                               game_hop_size, frames, voiced);
    if (stop.stop_requested()) throw std::runtime_error("PitchNet analysis cancelled");
    std::vector<std::pair<int,int>> regions;
    for (const auto& chunk : chunks) {
        const auto start = std::clamp(chunk.startSample / game_hop_size, 0, frames);
        const auto end = std::clamp(static_cast<int>(
            (static_cast<std::int64_t>(chunk.endSample) + game_hop_size - 1) / game_hop_size),
            start, frames);
        regions.emplace_back(start, end);
    }
    if (regions.empty()) regions.emplace_back(0, frames);

    std::vector<GAMEDetector::NoteEvent> kept;
    for (auto note : notes) {
        if (note.isRest || !std::isfinite(note.midiNote)) continue;
        note.startFrame = std::clamp(note.startFrame, 0, frames - 1);
        note.endFrame = std::clamp(note.endFrame, note.startFrame + 1, frames);
        if (note.endFrame - note.startFrame >= 3) kept.push_back(note);
    }
    std::sort(kept.begin(), kept.end(), [](const auto& a, const auto& b) {
        return a.startFrame < b.startFrame;
    });
    std::vector<noteedges::Span> spans;
    for (const auto& note : kept) spans.push_back({note.startFrame, note.endFrame});
    spans = noteedges::attachConsonants(std::move(spans), voiced, vad, labels, frames);
    const auto merged = noteedges::mergeSibilantOnly(spans, voiced, labels, regions);
    notes.clear();
    for (std::size_t i = 0; i < kept.size(); ++i) {
        if (!merged.kept[i]) continue;
        auto note = kept[i];
        note.startFrame = std::clamp(merged.spans[i].start, 0, frames - 1);
        note.endFrame = std::clamp(merged.spans[i].end, note.startFrame + 1, frames);
        bool has_voiced{};
        int breath_frames{};
        for (int frame = note.startFrame; frame < note.endFrame; ++frame) {
            has_voiced = has_voiced || voiced[static_cast<std::size_t>(frame)];
            breath_frames += breathsibilance::labelAt(labels, frame) == breathsibilance::Breath ? 1 : 0;
        }
        // Original PitchNet drops unvoiced notes dominated by breath.
        if (!has_voiced && breath_frames * 3 >= note.endFrame - note.startFrame) continue;
        notes.push_back(note);
    }
    if (stop.stop_requested()) throw std::runtime_error("PitchNet analysis cancelled");
}

struct PitchGrid {
    std::vector<float> f0;
    std::vector<std::uint8_t> voiced;
    std::vector<float> ratios;
};

float interpolate_frame(const std::vector<pitch::PitchFrame>& frames, double sample,
                        bool confidence) {
    if (frames.empty()) return 0.0f;
    if (sample <= static_cast<double>(frames.front().source_sample))
        return confidence ? frames.front().confidence : frames.front().hz;
    if (sample >= static_cast<double>(frames.back().source_sample))
        return confidence ? frames.back().confidence : frames.back().hz;
    const auto right = std::lower_bound(frames.begin(), frames.end(), sample,
        [](const pitch::PitchFrame& frame, double value) {
            return static_cast<double>(frame.source_sample) < value;
        });
    if (right == frames.begin()) return confidence ? right->confidence : right->hz;
    const auto left = std::prev(right);
    const auto span = static_cast<double>(right->source_sample - left->source_sample);
    const auto amount = span > 0.0 ? static_cast<float>((sample - left->source_sample) / span) : 0.0f;
    const auto a = confidence ? left->confidence : left->hz;
    const auto b = confidence ? right->confidence : right->hz;
    return a + (b - a) * amount;
}

PitchGrid make_pitch_grid(const audio::AudioData& source, const pitch::Analysis& analysis,
                          const PitchInstance& instance) {
    if (analysis.frames.empty()) throw std::runtime_error("PitchNet analysis has no F0 frames");
    const auto frame_count = static_cast<int>((source.frames() + psola_hop_size - 1) / psola_hop_size);
    PitchGrid grid;
    grid.f0.resize(static_cast<std::size_t>(frame_count));
    grid.voiced.resize(static_cast<std::size_t>(frame_count));
    grid.ratios.assign(static_cast<std::size_t>(frame_count), 1.0f);

    std::size_t voiced_count{};
    for (int frame = 0; frame < frame_count; ++frame) {
        const auto sample = std::min<Sample>(static_cast<Sample>(frame) * psola_hop_size,
                                             source.frames() - 1);
        const auto hz = interpolate_frame(analysis.frames, static_cast<double>(sample), false);
        const auto confidence = interpolate_frame(analysis.frames, static_cast<double>(sample), true);
        if (std::isfinite(hz) && hz > 0.0f && confidence >= swift_confidence_threshold) {
            grid.f0[static_cast<std::size_t>(frame)] = hz;
            grid.voiced[static_cast<std::size_t>(frame)] = 1;
            ++voiced_count;
        }
    }
    if (voiced_count == 0)
        throw std::runtime_error("PitchNet found no voiced frames for the edited source");

    // PSOLA expects dense F0 even where the voiced mask is false. Fill gaps
    // with the nearest valid period; the voiced mask still prevents pitch-
    // synchronous grains from crossing unvoiced regions.
    int previous = -1;
    for (int i = 0; i < frame_count; ++i) {
        if (grid.voiced[static_cast<std::size_t>(i)]) previous = i;
        else if (previous >= 0) grid.f0[static_cast<std::size_t>(i)] = grid.f0[static_cast<std::size_t>(previous)];
    }
    int next = -1;
    for (int i = frame_count - 1; i >= 0; --i) {
        if (grid.voiced[static_cast<std::size_t>(i)]) next = i;
        else if (next >= 0 && grid.f0[static_cast<std::size_t>(i)] <= 0.0f) grid.f0[static_cast<std::size_t>(i)] = grid.f0[static_cast<std::size_t>(next)];
    }
    if (grid.f0.front() <= 0.0f) {
        const auto first = std::find_if(grid.f0.begin(), grid.f0.end(), [](float value) { return value > 0.0f; });
        if (first != grid.f0.end()) std::fill(grid.f0.begin(), first, *first);
    }
    for (auto& hz : grid.f0) if (!(hz > 0.0f)) hz = 220.0f;

    auto edits = instance.edits;
    std::sort(edits.begin(), edits.end(), [](const auto& a, const auto& b) { return a.begin < b.begin; });
    Sample previous_end{};
    for (const auto& edit : edits) {
        if (edit.begin >= edit.end || edit.end > source.frames() ||
            !std::isfinite(edit.semitones) || !std::isfinite(edit.original_pitch))
            throw std::invalid_argument("Invalid MR Pitch note edit");
        if (edit.begin < previous_end)
            throw std::invalid_argument("Overlapping MR Pitch note edits are not supported by this render pass");
        previous_end = edit.end;
        if (std::abs(edit.semitones) <= 1.0e-9) continue;
        const auto ratio = static_cast<float>(std::pow(2.0, edit.semitones / 12.0));
        const auto first = std::max<Sample>(0, edit.begin / psola_hop_size);
        const auto last = std::min<Sample>(frame_count, (edit.end + psola_hop_size - 1) / psola_hop_size);
        bool has_voiced{};
        for (Sample frame = first; frame < last; ++frame) {
            const auto center = frame * psola_hop_size + psola_hop_size / 2;
            if (center < edit.begin || center >= edit.end) continue;
            grid.ratios[static_cast<std::size_t>(frame)] = ratio;
            has_voiced = has_voiced || grid.voiced[static_cast<std::size_t>(frame)] != 0;
        }
        if (!has_voiced)
            throw std::runtime_error("PitchNet found no voiced frames inside an edited note");
    }
    return grid;
}

std::vector<float> render_pitch_pcm(const audio::AudioData& source,
                                    const PitchInstance& instance,
                                    const pitch::Analysis& analysis,
                                    std::stop_token stop,
                                    std::function<void(float)> progress) {
    const auto grid = make_pitch_grid(source, analysis, instance);
    const auto frames = source.frames();
    const auto output_size = static_cast<std::size_t>(frames) * source.channels;
    std::vector<float> output(output_size);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    std::stop_callback stop_callback(stop, [cancel] { cancel->store(true, std::memory_order_release); });

    for (std::uint32_t channel = 0; channel < source.channels; ++channel) {
        if (stop.stop_requested()) throw std::runtime_error("PitchNet render cancelled");
        DspSynthesisRequest request;
        request.source = read_channel(source, channel, stop);
        request.sourceStartSample = 0;
        request.sourceFrame.resize(grid.ratios.size());
        for (std::size_t i = 0; i < request.sourceFrame.size(); ++i)
            request.sourceFrame[i] = static_cast<double>(i);
        request.pitchRatio = grid.ratios;
        request.sourceF0 = grid.f0;
        request.sourceVoiced = grid.voiced;
        request.hopSize = psola_hop_size;
        request.numOutputFrames = static_cast<int>(grid.ratios.size());
        request.sampleRate = static_cast<int>(source.sample_rate);
        request.preserveFormants = true;

        auto rendered = PsolaSynthesizer::render(request, cancel);
        if (stop.stop_requested() || cancel->load(std::memory_order_acquire))
            throw std::runtime_error("PitchNet render cancelled");
        if (rendered.size() < static_cast<std::size_t>(frames))
            throw std::runtime_error("PitchNet PSOLA returned an incomplete render");
        for (Sample frame = 0; frame < frames; ++frame)
            output[static_cast<std::size_t>(frame) * source.channels + channel] =
                rendered[static_cast<std::size_t>(frame)];
        if (progress) progress(static_cast<float>(channel + 1) / static_cast<float>(source.channels));
    }
    return output;
}

std::shared_ptr<const audio::StretchCache> make_cache_entry(
    std::shared_ptr<const audio::AudioData> source,
    std::shared_ptr<const audio::AudioData> data,
    const audio::StretchSourceFingerprint& fingerprint,
    std::uintmax_t bytes,
    std::stop_token stop) {
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    std::stop_callback callback(stop, [cancelled] { cancelled->store(true, std::memory_order_release); });
    audio::Waveform waveform(*data, cancelled);
    if (stop.stop_requested()) throw std::runtime_error("PitchNet cache preparation cancelled");
    return std::make_shared<audio::StretchCache>(audio::StretchCache{
        std::move(source), std::move(data), std::move(waveform), bytes,
        fingerprint.time, fingerprint.bytes
    });
}

std::shared_ptr<const audio::StretchCache> load_persistent_cache(
    const std::filesystem::path& path,
    std::shared_ptr<const audio::AudioData> source,
    const audio::StretchSourceFingerprint& fingerprint,
    std::uintmax_t bytes,
    std::stop_token stop) {
    const auto info = audio::inspect_wav(path);
    if (info.sample_rate != source->sample_rate || info.channels != source->channels ||
        info.frame_count != source->frames() || info.format != 3 || info.bits != 32 ||
        std::filesystem::file_size(path) != bytes + 44)
        throw std::invalid_argument("Invalid generated PitchNet cache WAV");
    auto data = std::make_shared<audio::AudioData>(audio::open_wav(path, 0));
    return make_cache_entry(std::move(source), std::move(data), fingerprint, bytes, stop);
}

} // namespace

struct PitchNetProcessor::Impl {
    explicit Impl(std::filesystem::path directory)
        : models_directory(directory.empty() ? default_model_directory() : std::move(directory)) {}

    void ensure_loaded() {
        if (loaded) return;
        const auto swift_file = models_directory / "swift_f0.onnx";
        const auto game_directory = models_directory / "GAME";
        if (!std::filesystem::is_regular_file(swift_file) || !std::filesystem::is_directory(game_directory))
            throw std::runtime_error("PitchNet model files are missing from the application PitchNet/models directory");
        if (!swift.loadModel(juce::File(juce_path(swift_file))))
            throw std::runtime_error("PitchNet SwiftF0 model load failed: " + swift.getLastError().toStdString());
        if (!game.loadModels(juce::File(juce_path(game_directory)), GPUProvider::CPU, 0))
            throw std::runtime_error("PitchNet GAME model load failed: " + game.getLastError().toStdString());
        game.setNumD3PMSteps(1);
        loaded = true;
    }

    std::filesystem::path models_directory;
    std::mutex mutex;
    SwiftF0PitchDetector swift;
    GAMEDetector game;
    bool loaded{};
};

PitchNetProcessor::PitchNetProcessor(std::filesystem::path models_directory)
    : impl_(std::make_unique<Impl>(std::move(models_directory))) {}
PitchNetProcessor::~PitchNetProcessor() = default;

std::string PitchNetProcessor::analysis_recipe() {
    static const auto digest = sha256(
        "MR-Pitch-Analysis-v1|SessionLoops/PitchNet@" + std::string(pitchnet_commit) +
        "|SwiftF0:swift_f0.onnx|SwiftF0:16000Hz/256hop/confidence0.5/fmin46.875/fmax2093.75"
        "|GAME:openvpi/GAME@v1.0.3-small-onnx:sha256=" +
        "00ba0c64115b6b874d9ea4afd3e6cf822abda2a04e52569233b0a044fd40e4e8"
        "|GAME:44100Hz/512hop/D3PM-steps1|PitchNet:NoteEdges/BreathSibilance-v1");
    return digest;
}

std::string PitchNetProcessor::render_cache_key(const PitchInstance& instance,
                                                std::uint32_t channels) {
    std::ostringstream key;
    key.imbue(std::locale::classic());
    key << "MR-Pitch-Render-v1|" << pitchnet_commit << '|' << psola_revision << '|'
        << instance.analysis.source_sha256 << '|' << instance.analysis.recipe << '|'
        << instance.analysis.sample_rate << '|' << instance.analysis.source_frames << '|'
        << channels << '|' << instance.bypass;
    for (const auto& edit : instance.edits) {
        key << '|' << edit.begin << ':' << edit.end << ':'
            << std::hex << std::bit_cast<std::uint64_t>(edit.original_pitch) << ':'
            << std::bit_cast<std::uint64_t>(edit.semitones) << std::dec;
    }
    return sha256(key.str());
}

pitch::Analysis PitchNetProcessor::analyze(
    const std::shared_ptr<const audio::AudioData>& source,
    const PitchAnalysisKey& key,
    std::stop_token stop,
    std::function<void(float)> progress) {
    if (!source) throw std::invalid_argument("Missing PitchNet source audio");
    validate_source(*source);
    if (key.recipe != analysis_recipe())
        throw std::invalid_argument("PitchNet analysis recipe mismatch; re-analyze with the current PitchNet recipe");
    const auto fingerprint = audio::fingerprint_stretch_source(*source, stop);
    validate_key(*source, key, fingerprint);

    auto mono = read_mono(*source, stop);
    if (progress) progress(0.08f);
    std::vector<float> f0;
    std::vector<float> confidence;
    std::vector<GAMEDetector::NoteEvent> notes;
    std::vector<GAMEDetector::ChunkRange> chunks;
    {
        std::lock_guard lock(impl_->mutex);
        impl_->ensure_loaded();
        if (stop.stop_requested()) throw std::runtime_error("PitchNet analysis cancelled");
        f0 = impl_->swift.extractF0(mono.data(), static_cast<int>(mono.size()),
                                    static_cast<int>(source->sample_rate));
        confidence = impl_->swift.getLastConfidence();
        if (f0.empty() || confidence.empty())
            throw std::runtime_error("PitchNet SwiftF0 returned no analysis frames");
        if (stop.stop_requested()) throw std::runtime_error("PitchNet analysis cancelled");
        notes = impl_->game.detectNotesWithProgress(
            mono.data(), static_cast<int>(mono.size()), static_cast<int>(source->sample_rate),
            [&](double value) {
                if (progress) progress(0.45f + 0.45f * static_cast<float>(std::clamp(value, 0.0, 1.0)));
            });
        chunks = impl_->game.getLastChunkRanges();
        const auto error = impl_->game.getLastError();
        if (error.isNotEmpty())
            throw std::runtime_error("PitchNet GAME analysis failed: " + error.toStdString());
    }
    if (stop.stop_requested()) throw std::runtime_error("PitchNet analysis cancelled");

    refine_game_notes(notes, chunks, mono, f0, static_cast<int>(source->sample_rate), stop);

    pitch::Analysis result;
    result.key = key;
    const auto count = std::min(f0.size(), confidence.size());
    result.frames.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto sample = static_cast<Sample>(std::llround(
            static_cast<double>(i) * SwiftF0PitchDetector::FRAME_TIME * source->sample_rate));
        if (sample >= source->frames()) break;
        result.frames.push_back({sample, f0[i], confidence[i]});
    }
    result.notes.reserve(notes.size());
    for (const auto& note : notes) {
        if (note.isRest || note.endFrame <= note.startFrame || !std::isfinite(note.midiNote)) continue;
        const auto begin = static_cast<Sample>(std::llround(
            static_cast<double>(note.startFrame) * game_hop_size * source->sample_rate / game_sample_rate));
        const auto end = static_cast<Sample>(std::llround(
            static_cast<double>(note.endFrame) * game_hop_size * source->sample_rate / game_sample_rate));
        const auto clamped_begin = std::clamp(begin, Sample{0}, source->frames());
        const auto clamped_end = std::clamp(end, Sample{0}, source->frames());
        if (clamped_end > clamped_begin)
            result.notes.push_back({clamped_begin, clamped_end, static_cast<double>(note.midiNote)});
    }
    const auto after = audio::fingerprint_stretch_source(*source, stop);
    if (after.digest != fingerprint.digest || after.time != fingerprint.time || after.bytes != fingerprint.bytes)
        throw std::runtime_error("PitchNet source changed during analysis");
    if (progress) progress(1.0f);
    return result;
}

std::shared_ptr<const audio::StretchCache> PitchNetProcessor::prepare_cache(
    std::shared_ptr<const audio::AudioData> source,
    const PitchInstance& instance,
    const pitch::Analysis& analysis,
    const std::filesystem::path& project_root,
    std::stop_token stop,
    std::function<void(float)> progress) {
    if (!source) throw std::invalid_argument("Missing PitchNet render source");
    validate_source(*source);
    if (!has_effective_edits(instance)) return {};
    if (instance.analysis != analysis.key || analysis.key.recipe != analysis_recipe())
        throw std::invalid_argument("PitchNet render analysis does not match the clip instance");

    const auto fingerprint = audio::fingerprint_stretch_source(*source, stop);
    validate_key(*source, instance.analysis, fingerprint);
    const auto frames = source->frames();
    const auto bytes = static_cast<std::uintmax_t>(frames) * source->channels * sizeof(float);
    if (bytes > max_cache_bytes)
        throw std::invalid_argument("PitchNet cache exceeds 512 MiB; split the source region first");
    const auto key = render_cache_key(instance, source->channels);

    auto load = [&](const std::filesystem::path& path) {
        auto entry = load_persistent_cache(path, source, fingerprint, bytes, stop);
        const auto after = audio::fingerprint_stretch_source(*source, stop);
        if (after.digest != fingerprint.digest || after.time != fingerprint.time || after.bytes != fingerprint.bytes)
            throw std::runtime_error("PitchNet source changed while opening its cache");
        if (progress) progress(1.0f);
        return entry;
    };

    std::filesystem::path persistent;
    if (!project_root.empty()) {
        const auto directory = pitch_cache_directory(project_root);
        persistent = directory / ("pitch-" + key + ".wav");
        if (!plain_path(persistent)) throw std::runtime_error("PitchNet cache file must not be a link");
        if (std::filesystem::exists(persistent)) {
            if (!std::filesystem::is_regular_file(persistent))
                throw std::runtime_error("Invalid PitchNet cache path");
            try {
                return load(persistent);
            } catch (const std::exception&) {
                if (stop.stop_requested()) throw;
                const auto after = audio::fingerprint_stretch_source(*source, stop);
                if (after.digest != fingerprint.digest || after.time != fingerprint.time || after.bytes != fingerprint.bytes)
                    throw;
                std::filesystem::remove(persistent);
            }
        }
        audio::validate_stretch_disk_space(bytes + 44, std::filesystem::space(directory).available);
    }

    if (progress) progress(0.0f);
    auto output = render_pitch_pcm(*source, instance, analysis, stop,
        [&](float value) { if (progress) progress(0.1f + value * 0.75f); });
    if (stop.stop_requested()) throw std::runtime_error("PitchNet render cancelled");
    const auto after = audio::fingerprint_stretch_source(*source, stop);
    if (after.digest != fingerprint.digest || after.time != fingerprint.time || after.bytes != fingerprint.bytes)
        throw std::runtime_error("PitchNet source changed during render");

    if (persistent.empty()) {
        auto data = std::make_shared<audio::AudioData>();
        data->sample_rate = source->sample_rate;
        data->channels = source->channels;
        data->samples = std::move(output);
        auto entry = make_cache_entry(std::move(source), std::move(data), fingerprint, bytes, stop);
        if (progress) progress(1.0f);
        return entry;
    }

    audio::MasterRenderSource render_source = [&](const audio::OfflineRenderCallbacks& callbacks) {
        audio::OfflineRenderProgress state{};
        state.total = frames;
        if (callbacks.continue_render && !callbacks.continue_render(state)) return audio::OfflineRenderResult{};
        std::vector<float> stereo(static_cast<std::size_t>(4096) * 2);
        Sample written{};
        float peak{};
        while (written < frames) {
            if (stop.stop_requested()) return audio::OfflineRenderResult{false, written, peak};
            const auto count = std::min<Sample>(4096, frames - written);
            for (Sample i = 0; i < count; ++i) {
                const auto base = static_cast<std::size_t>(written + i) * source->channels;
                const auto left = output[base];
                const auto right = source->channels == 1 ? left : output[base + 1];
                stereo[static_cast<std::size_t>(i) * 2] = left;
                stereo[static_cast<std::size_t>(i) * 2 + 1] = right;
                peak = std::max({peak, std::abs(left), std::abs(right)});
            }
            if (callbacks.write_stereo)
                callbacks.write_stereo(std::span<const float>(stereo).first(static_cast<std::size_t>(count) * 2));
            written += count;
            state.processed = written;
            state.written = written;
            if (callbacks.continue_render && !callbacks.continue_render(state))
                return audio::OfflineRenderResult{false, written, peak};
        }
        return audio::OfflineRenderResult{true, written, peak};
    };
    audio::WavExportCallbacks callbacks;
    callbacks.stop = stop;
    callbacks.continue_render = [&](const audio::OfflineRenderProgress& state) {
        if (progress) progress(0.85f + 0.15f * static_cast<float>(
            static_cast<double>(state.processed) / static_cast<double>(std::max<Sample>(1, frames))));
        return !stop.stop_requested();
    };
    callbacks.continue_conversion = [&](float) { return !stop.stop_requested(); };
    const auto exported = audio::export_native_float_wav(
        persistent, source->sample_rate, frames, render_source, callbacks, source->channels);
    if (!exported.completed || exported.frames != frames || stop.stop_requested())
        throw std::runtime_error("PitchNet cache publication cancelled or incomplete");

    auto entry = load(persistent);
    if (progress) progress(1.0f);
    return entry;
}

} // namespace mrs::desktop
