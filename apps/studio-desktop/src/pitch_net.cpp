#include <mrs/pitch_net.hpp>
#include <mrs/pitch_tone.hpp>
#include <Audio/Synthesis/FormantShifter.h>
#include <Utils/NoteGainCurve.h>
#include <mrs/sha256.hpp>

#include <Audio/SwiftF0PitchDetector.h>
#include <Audio/OctaveErrorRepair.h>
#include <Audio/GAMEDetector.h>
#include <Utils/OnnxRuntime.h>
#include <mrs_pitchnet_note_edges.hpp>
#include <Utils/AudioResampler.h>
#include <Audio/Synthesis/PsolaSynthesizer.h>
#include <Utils/BasePitchCurve.h>
#include "pitch_net_incremental.hpp"
#include <JuceHeader.h>

#include <algorithm>
#include <atomic>
#include <span>
#include <string_view>
#include <array>
#include <bit>
#include <cmath>
#include <chrono>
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
constexpr std::string_view pitchnet_commit = "871e8dc675016552bdad9e48310a98fd2904df58";
// Saved PANA data from 0.23.4-fix2 uses the same frame and PSOLA contracts.
constexpr std::string_view legacy_commit = "bf41c3b81a2b7abd74813a0638db26d22682ac6c";
constexpr std::string_view legacy_recipe = "d439d97033cbb1027940ea6f4b860a7b5c89b105b91465d470298f9deb1c8dba";
constexpr std::string_view psola_revision = "pitchnet-psola-regional-v3";
constexpr std::uint32_t swift_sample_rate = 16000;
constexpr int swift_hop_size = 256;
constexpr int game_sample_rate = 44100;
constexpr int game_hop_size = 512;
constexpr int psola_hop_size = 512; // upstream grid at 44.1 kHz
constexpr float swift_confidence_threshold = 0.5f;
constexpr std::uintmax_t max_cache_bytes = 512ull * 1024 * 1024;
constexpr std::uintmax_t max_working_bytes = 512ull * 1024 * 1024;
using DiagnosticClock = std::chrono::steady_clock;
double diagnostic_elapsed_ms(DiagnosticClock::time_point begin) {
    return std::chrono::duration<double, std::milli>(DiagnosticClock::now() - begin).count();
}

bool has_effective_edits(const PitchInstance& instance) {
    return pitch::has_audio_edits(instance);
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
                                std::stop_token stop, Sample begin = 0, Sample end = -1) {
    if (end < 0) end = source.frames();
    if (begin < 0 || end < begin || end > source.frames() || channel >= source.channels)
        throw std::invalid_argument("Invalid PitchNet PCM slice");
    std::vector<float> samples(static_cast<std::size_t>(end - begin));
    std::vector<float> block(static_cast<std::size_t>(4096) * source.channels);
    for (Sample first = begin; first < end;) {
        if (stop.stop_requested()) throw std::runtime_error("PitchNet render cancelled");
        const auto count = std::min<Sample>(4096, end - first);
        auto chunk = std::span<float>(block).first(static_cast<std::size_t>(count) * source.channels);
        if (source.file) source.file->read(first, chunk);
        else std::copy_n(source.samples.begin() + static_cast<std::ptrdiff_t>(first * source.channels),
                         chunk.size(), chunk.begin());
        for (Sample i = 0; i < count; ++i) {
            samples[static_cast<std::size_t>(first - begin + i)] =
                chunk[static_cast<std::size_t>(i) * source.channels + channel];
        }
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

// Adapt the pinned PitchNet EditorController::segmentIntoNotesImpl note-edge
// path to MR Studio's sample coordinates. Use the actual upstream DSP/helpers,
// not a new segmentation heuristic. All work happens on the analysis worker.
// The detector can alternate between two octaves throughout an actual leap.
// Check only proposed changes on the original PCM, outside the audio thread.
// Measure coherent energy over integral cycles of the lower candidate.
double tone_power(const std::vector<float>& mono, int rate, double hz,
                  std::size_t start, std::size_t end) {
    const double coefficient = 2.0 * std::cos(2.0 * juce::MathConstants<double>::pi * hz / rate);
    double a = 0.0, b = 0.0;
    for (auto i = start; i < end; ++i) {
        const double next = mono[i] + coefficient * a - b;
        b = a;
        a = next;
    }
    return a * a + b * b - coefficient * a * b;
}

void repair_detector_frames(std::vector<float>& f0, const std::vector<float>& mono,
                            int rate, std::stop_token stop) {
    const auto raw = f0;
    constexpr double hop = SwiftF0PitchDetector::FRAME_TIME;
    if (!octaverepair::repairOctaveJumps(f0, hop)) return;
    for (std::size_t i = 0; i < f0.size(); ++i) {
        if (raw[i] == f0[i] || !(raw[i] > 0) || !(f0[i] > 0)) continue;
        if (stop.stop_requested()) throw std::runtime_error("PitchNet analysis cancelled");
        const auto low = std::min<double>(raw[i], f0[i]);
        const auto cycles = std::max(3.0, std::round(low * 0.04));
        const auto n = static_cast<std::size_t>(std::llround(cycles * rate / low));
        const auto center = static_cast<std::size_t>(std::llround(static_cast<double>(i) * hop * rate));
        if (center < n / 2 || center - n / 2 + n > mono.size()) continue;
        const auto start = center - n / 2;
        const auto original = tone_power(mono, rate, raw[i], start, start + n);
        const auto proposed = tone_power(mono, rate, f0[i], start, start + n);
        // Veto only with strong evidence (~12 dB) for the detected pitch.
        constexpr double power_ratio = 16.0;
        if (original > power_ratio * proposed) f0[i] = raw[i];
    }
}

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
    int hop{};
    std::vector<float> f0;
    std::vector<std::uint8_t> voiced;
    std::vector<float> ratios;
    std::vector<std::uint8_t> drawn_dry;
    bool keeps_dry(std::size_t frame) const noexcept {
        return frame<drawn_dry.size()&&drawn_dry[frame]!=0;
    }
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

int scale_44100(int samples, std::uint32_t rate) {
    return std::max(1, static_cast<int>(std::lround(static_cast<double>(samples) * rate / game_sample_rate)));
}

PitchGrid make_pitch_grid(Sample source_frames, std::uint32_t sample_rate, const pitch::Analysis& analysis,
                          const PitchInstance& instance) {
    if (analysis.frames.empty()) throw std::runtime_error("PitchNet analysis has no F0 frames");
    PitchGrid grid;
    // Keep the upstream frame duration when rendering native-rate PCM.
    // 44.1 kHz uses exactly the upstream 512-sample grid.
    grid.hop = scale_44100(psola_hop_size, sample_rate);
    const int hop = grid.hop;
    const auto frame_count = static_cast<int>((source_frames + hop - 1) / hop);
    grid.f0.resize(static_cast<std::size_t>(frame_count));
    grid.voiced.resize(static_cast<std::size_t>(frame_count));
    grid.ratios.assign(static_cast<std::size_t>(frame_count), 1.0f);

    std::size_t voiced_count{};
    for (int frame = 0; frame < frame_count; ++frame) {
        const auto sample = std::min<Sample>(static_cast<Sample>(frame) * hop, source_frames - 1);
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

    // PitchCurveProcessor::interpolateWithUvMask: log-F0 interpolation
    // across unvoiced gaps, with the original voicing mask kept separately.
    int previous = -1;
    for (int i = 0; i < frame_count; ++i) {
        if (!grid.voiced[static_cast<std::size_t>(i)]) continue;
        const float right = grid.f0[static_cast<std::size_t>(i)];
        if (previous < 0) {
            std::fill(grid.f0.begin(), grid.f0.begin() + i, right);
        } else {
            const float left = grid.f0[static_cast<std::size_t>(previous)];
            for (int j = previous + 1; j < i; ++j) {
                const float t = static_cast<float>(j - previous) / static_cast<float>(i - previous);
                grid.f0[static_cast<std::size_t>(j)] = std::exp(std::log(left) * (1.0f - t) + std::log(right) * t);
            }
        }
        previous = i;
    }
    std::fill(grid.f0.begin() + previous + 1, grid.f0.end(), grid.f0[static_cast<std::size_t>(previous)]);

    // In pitch-only mode the source delta contour is unchanged. The new
    // base minus the old base is the pitch shift. BasePitchCurve is linear,
    // so smoothing the note shifts directly is equivalent, and also avoids
    // a second full base curve. Gaps keep the analysed pitch.
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(frame_count), std::uint8_t{0});
    std::vector<float> shifts(static_cast<std::size_t>(frame_count), 0.0f);
    std::vector<float> contour_shifts;
    std::vector<double> drift_weights;
    struct LocalComponents {
        double delta{},center{},drift{},modulation{},mod_response{},left{},right{},draw{};
    };
    std::vector<LocalComponents> local;
    std::vector<float> center_shifts;
    if(!instance.segment_overrides.empty()){
        local.resize(static_cast<std::size_t>(frame_count));
        center_shifts.resize(local.size());
    }
    const auto visit = [&](Sample begin, Sample end, auto&& fn) {
        const auto first = std::max<Sample>(0, begin / hop);
        const auto last = std::min<Sample>(frame_count, (end + hop - 1) / hop);
        for (Sample frame = first; frame < last; ++frame) {
            const auto center = std::min(source_frames - 1, frame * hop + hop / 2);
            if (center >= begin && center < end) fn(static_cast<std::size_t>(frame));
        }
    };
    for (const auto& note : analysis.notes)
        visit(note.begin, note.end, [&](std::size_t i) { covered[i] = std::uint8_t{1}; });

    auto edits = instance.edits;
    std::sort(edits.begin(), edits.end(), [](const auto& a, const auto& b) { return a.begin < b.begin; });
    Sample previous_end{};
    for (const auto& edit : edits) {
        if (edit.begin < 0 || edit.begin >= edit.end || edit.end > source_frames ||
            !std::isfinite(edit.pitch_shift()) || !std::isfinite(edit.original_pitch) ||
            !std::isfinite(edit.drift_correction) || edit.drift_correction<0 || edit.drift_correction>1 ||
            !std::isfinite(edit.contour.modulation)||edit.contour.modulation<0||edit.contour.modulation>2||
            !std::isfinite(edit.contour.left_slope)||std::abs(edit.contour.left_slope)>12||
            !std::isfinite(edit.contour.right_slope)||std::abs(edit.contour.right_slope)>12||
            !valid_pitch_curve(edit.drawn_curve,edit.begin,edit.end))
            throw std::invalid_argument("Invalid MR Pitch note edit");
        if (edit.begin < previous_end)
            throw std::invalid_argument("Overlapping MR Pitch note edits are not supported by this render pass");
        previous_end = edit.end;
        if (!pitch::affects_audio(edit)) continue;
        bool has_voiced{};
        if(!edit.drawn_curve.empty()&&grid.drawn_dry.empty())
            grid.drawn_dry.resize(grid.voiced.size());
        auto first=static_cast<std::size_t>(frame_count);
        std::size_t end{};
        visit(edit.begin, edit.end, [&](std::size_t i) {
            first=std::min(first,i);
            end=i+1;
            covered[i] = std::uint8_t{1};
            shifts[i] = static_cast<float>(edit.pitch_shift());
            if(!local.empty())center_shifts[i]=static_cast<float>(edit.center_offset);
            has_voiced = has_voiced || grid.voiced[i] != 0;
            if(!edit.drawn_curve.empty()&&!grid.voiced[i])grid.drawn_dry[i]=1;
        });
        if (!has_voiced)
            throw std::runtime_error("PitchNet found no voiced frames inside an edited note");
        if(edit.drift_correction<=0&&edit.contour==PitchContour{}&&edit.drawn_curve.empty())continue;
        const bool removeDrift=edit.drift_correction>0&&end-first>=2;
        if(removeDrift&&drift_weights.empty()){
            // PitchNet scalePitchDrift uses a symmetric 2 Hz Gaussian with
            // edge normalization and measures the residual around the blob.
            constexpr double two_pi=6.283185307179586;
            const auto sigma=std::sqrt(std::log(2.0))/(two_pi*2.0)*sample_rate/static_cast<double>(hop);
            const auto radius=static_cast<std::size_t>(std::ceil(3.0*sigma));
            drift_weights.resize(radius+1);
            for(std::size_t i=0;i<drift_weights.size();++i){
                const double distance=static_cast<double>(i)/sigma;
                drift_weights[i]=std::exp(-0.5*distance*distance);
            }
        }
        if(contour_shifts.empty())contour_shifts.resize(static_cast<std::size_t>(frame_count));
        std::vector<double> residual(end-first);
        for(std::size_t i=first;i<end;++i)
            residual[i-first]=69.0+12.0*std::log2(grid.f0[i]/440.0)-edit.original_pitch;
        const bool voicedLeft=first>0&&grid.voiced[first-1]&&grid.voiced[first];
        const bool voicedRight=end<grid.voiced.size()&&grid.voiced[end-1]&&grid.voiced[end];
        // Match the source join taper while keeping the summed pitch offset
        // from the two slope controls zero across voiced frames.
        const auto position = [first, end](std::size_t i) {
            return end - first < 2 ? 0.0 : static_cast<double>(i - first) / static_cast<double>(end - first - 1);
        };
        const auto ease=[](std::size_t distance){
            const auto t=static_cast<double>(std::min<std::size_t>(distance,3))/3.0;
            return t*t*(3.0-2.0*t);
        };
        const auto edgeBlend = [&](std::size_t i) {
            return (voicedLeft?ease(i-first):1.0)*(voicedRight?ease(end-1-i):1.0);
        };
        double weightedPosition{}, totalWeight{};
        if(edit.contour.left_slope != 0.0 || edit.contour.right_slope != 0.0) {
            for(auto i=first;i<end;++i) {
                if(!grid.voiced[i]) continue;
                const auto weight=edgeBlend(i);
                totalWeight+=weight;
                weightedPosition+=position(i)*weight;
            }
        }
        const auto pivot=totalWeight>0.0?weightedPosition/totalWeight:0.0;
        for(std::size_t i=first;i<end;++i){
            if(!grid.voiced[i])continue;
            double contour=(edit.contour.modulation-1.0)*residual[i-first];
            double drift{};
            if(removeDrift){
                const auto radius=drift_weights.size()-1;
                double sum=0.0,weight=0.0;
                for(auto j=i-std::min(radius,i-first);j<=std::min(end-1,i+radius);++j){
                    const auto w=drift_weights[std::max(i,j)-std::min(i,j)];
                    sum+=w*residual[j-first];
                    weight+=w;
                }
                drift=-edit.drift_correction*sum/weight;
                contour+=(edit.contour.modulation-1.0)*drift;
            }
            const auto slopePosition=position(i)-pivot;
            const auto left=-edit.contour.left_slope*slopePosition;
            const auto right=edit.contour.right_slope*slopePosition;
            const auto sample=std::min(source_frames-1,static_cast<Sample>(i)*hop+hop/2);
            contour+=left+right+drawn_pitch_offset(edit.drawn_curve,edit.begin,edit.end,sample);
            const auto blend=edgeBlend(i);
            contour_shifts[i]=static_cast<float>(drift+contour*blend);
            if(!local.empty()){
                auto& parts=local[i];
                parts.drift=drift;
                parts.mod_response=(edit.contour.modulation-1.0)*blend;
                parts.modulation=parts.mod_response*(residual[i-first]+drift);
                parts.left=left*blend;
                parts.right=right*blend;
                parts.draw=drawn_pitch_offset(edit.drawn_curve,edit.begin,edit.end,sample)*blend;
            }
        }
    }
    std::vector<BasePitchCurve::NoteSegment> segments;
    for (int i = 0; i < frame_count;) {
        const auto index = static_cast<std::size_t>(i);
        if (!covered[index]) { ++i; continue; }
        const int first = i++;
        while (i < frame_count && covered[static_cast<std::size_t>(i)] &&
               shifts[static_cast<std::size_t>(i)] == shifts[index]) ++i;
        segments.push_back({first, i, shifts[index]});
    }
    const auto curve = BasePitchCurve::generateForNotes(segments, frame_count);
    if (curve.size() != grid.ratios.size())
        throw std::runtime_error("PitchNet base pitch curve generation failed");
    for (std::size_t i = 0; i < grid.ratios.size(); ++i)
        if (covered[i]) grid.ratios[i] = std::pow(2.0f,(curve[i]+(contour_shifts.empty()?0.0f:contour_shifts[i]))/12.0f);
    if(!local.empty()){
        // Center is a separate linear base component. Keep the actual legacy
        // ratio above, and change only the requested component by its delta.
        std::vector<BasePitchCurve::NoteSegment> center_segments;
        for(int i=0;i<frame_count;){
            const auto index=static_cast<std::size_t>(i);
            if(!covered[index]){++i;continue;}
            const int first=i++;
            while(i<frame_count&&covered[static_cast<std::size_t>(i)]&&
                center_shifts[static_cast<std::size_t>(i)]==center_shifts[index])++i;
            center_segments.push_back({first,i,center_shifts[index]});
        }
        const auto center_curve=BasePitchCurve::generateForNotes(center_segments,frame_count);
        if(center_curve.size()!=local.size())throw std::runtime_error("PitchNet center curve generation failed");
        for(std::size_t i=0;i<local.size();++i)local[i].center=center_curve[i];
        using Parameter=PitchSegmentParameter;
        Sample support_end{};auto previous_parameter=Parameter::restore;
        std::vector<double> inheritedSlope;
        for(const auto& item:instance.segment_overrides){
            if(item.parameter==Parameter::transition) continue;
            if(!valid_segment_override(item,source_frames)||item.parameter<previous_parameter||
                (item.parameter==previous_parameter&&item.begin<support_end))
                throw std::invalid_argument("Invalid MR Pitch segment correction");
            const bool startsParameter=previous_parameter!=item.parameter;
            previous_parameter=item.parameter;support_end=item.end;
            if(startsParameter&&(item.parameter==Parameter::left_slope||item.parameter==Parameter::right_slope)) {
                inheritedSlope.resize(local.size());
                for(std::size_t i=0;i<local.size();++i)
                    inheritedSlope[i]=item.parameter==Parameter::left_slope?local[i].left:local[i].right;
            }
            auto first=local.size();std::size_t end{};
            visit(item.domain_begin,item.domain_end,[&](std::size_t i){first=std::min(first,i);end=i+1;});
            if(first>=end)continue;
            const bool voicedLeft=first>0&&grid.voiced[first-1]&&grid.voiced[first];
            const bool voicedRight=end<grid.voiced.size()&&grid.voiced[end-1]&&grid.voiced[end];
            const auto fade=std::min<std::size_t>(3,std::max<std::size_t>(1,(end-first)/2));
            const auto ease=[fade](std::size_t distance){
                const auto t=std::min(1.0,(static_cast<double>(distance)+0.5)/static_cast<double>(fade));
                return t*t*(3.0-2.0*t);
            };
            if(item.parameter==Parameter::draw&&!item.curve.empty()&&grid.drawn_dry.empty())
                grid.drawn_dry.resize(grid.voiced.size());
            if(item.parameter==Parameter::drift&&item.value>0.0&&drift_weights.empty()){
                constexpr double two_pi=6.283185307179586;
                const auto sigma=std::sqrt(std::log(2.0))/(two_pi*2.0)*sample_rate/static_cast<double>(hop);
                const auto radius=static_cast<std::size_t>(std::ceil(3.0*sigma));
                drift_weights.resize(radius+1);
                for(std::size_t i=0;i<drift_weights.size();++i){
                    const auto distance=static_cast<double>(i)/sigma;
                    drift_weights[i]=std::exp(-0.5*distance*distance);
                }
            }
            const auto amountAt = [&](std::size_t i) {
                return (voicedLeft?ease(i-first):1.0)*(voicedRight?ease(end-1-i):1.0);
            };
            const auto rawSlope = [&](std::size_t i) {
                if(end-first<2) return 0.0;
                const auto position=static_cast<double>(i-first)/static_cast<double>(end-first-1);
                return item.value*(item.parameter==Parameter::left_slope?1.0-position:position);
            };
            double slopeOffset{};
            if(item.parameter==Parameter::left_slope||item.parameter==Parameter::right_slope) {
                // In a split/merged note a new slope replaces an inherited
                // contribution. Center the change over its stable domain.
                // If a later edit replaces only part of the domain, keep the
                // surviving ramp and its compensation unchanged.
                double changeSum{}, weightSum{};
                visit(item.domain_begin,item.domain_end,[&](std::size_t i){
                    if(!grid.voiced[i]) return;
                    const auto old=inheritedSlope[i];
                    const auto weight=amountAt(i);
                    changeSum+=(rawSlope(i)-old)*weight;
                    weightSum+=weight;
                });
                if(weightSum>0.0) slopeOffset=changeSum/weightSum;
            }
            visit(item.begin,item.end,[&](std::size_t i){
                if(!grid.voiced[i]){
                    if(item.parameter==Parameter::draw&&!item.curve.empty())grid.drawn_dry[i]=1;
                    return;
                }
                auto& parts=local[i];
                const auto amount=amountAt(i);
                const auto replace_component=[&](double& old,double target){
                    const auto change=(target-old)*amount;
                    old+=change;parts.delta+=change;
                };
                switch(item.parameter){
                    case Parameter::restore:{
                        // Restore the original pitch, keeping any new controls
                        // applied after Restore. Unvoiced mask remains intact.
                        parts.delta-=12.0*std::log2(grid.ratios[i])*amount;
                        const auto keep=1.0-amount;
                        parts.center*=keep;parts.drift*=keep;parts.modulation*=keep;
                        parts.mod_response*=keep;parts.left*=keep;parts.right*=keep;parts.draw*=keep;
                        break;
                    }
                    case Parameter::center:replace_component(parts.center,item.value);break;
                    case Parameter::drift:{
                        double target{};
                        if(item.value>0.0&&end-first>=2){
                            const auto radius=drift_weights.size()-1;
                            double sum{},weight{};
                            for(auto j=i-std::min(radius,i-first);j<=std::min(end-1,i+radius);++j){
                                const auto w=drift_weights[std::max(i,j)-std::min(i,j)];
                                sum+=w*(69.0+12.0*std::log2(grid.f0[j]/440.0)-item.reference);
                                weight+=w;
                            }
                            target=-item.value*sum/weight;
                        }
                        const auto before=parts.drift;
                        replace_component(parts.drift,target);
                        // Preserve the currently effective modulation setting
                        // when only the slow trend is replaced.
                        const auto coupled=parts.mod_response*(parts.drift-before);
                        parts.modulation+=coupled;parts.delta+=coupled;
                        break;
                    }
                    case Parameter::modulation:{
                        const auto residual=69.0+12.0*std::log2(grid.f0[i]/440.0)-item.reference;
                        replace_component(parts.modulation,(item.value-1.0)*(residual+parts.drift));
                        parts.mod_response=std::lerp(parts.mod_response,item.value-1.0,amount);
                        break;
                    }
                    case Parameter::left_slope:replace_component(parts.left,rawSlope(i)-slopeOffset);break;
                    case Parameter::right_slope:replace_component(parts.right,rawSlope(i)-slopeOffset);break;
                    case Parameter::transition:break; // applied to the completed contour below
                    case Parameter::draw:{
                        const auto sample=std::min(source_frames-1,static_cast<Sample>(i)*hop+hop/2);
                        replace_component(parts.draw,drawn_pitch_offset(item.curve,item.domain_begin,item.domain_end,sample));
                        break;
                    }
                }
            });
        }
        for(std::size_t i=0;i<local.size();++i)if(local[i].delta!=0.0)
            grid.ratios[i]*=static_cast<float>(std::pow(2.0,local[i].delta/12.0));
    }
    // Add local offsets after the original contour is fully evaluated. In
    // particular, do not recalculate drift or redraw the old note at a cut.
    // The short transition stays on the newly edited side of a voiced join.
    Sample shift_end{};
    for(const auto& span:instance.segment_shifts){
        if(span.begin<shift_end||span.end<=span.begin||span.end>source_frames||
            !std::isfinite(span.semitones)||std::abs(span.semitones)<=1.0e-9||std::abs(span.semitones)>48)
            throw std::invalid_argument("Invalid MR Pitch segment shift");
        shift_end=span.end;
        auto first=static_cast<std::size_t>(frame_count);
        std::size_t end{};
        visit(span.begin,span.end,[&](std::size_t i){first=std::min(first,i);end=i+1;});
        if(first>=end)continue;
        const bool voicedLeft=first>0&&grid.voiced[first-1]&&grid.voiced[first];
        const bool voicedRight=end<grid.voiced.size()&&grid.voiced[end-1]&&grid.voiced[end];
        const auto fade=std::min<std::size_t>(3,std::max<std::size_t>(1,(end-first)/2));
        const auto ease=[fade](std::size_t distance){
            const auto t=std::min(1.0,(static_cast<double>(distance)+0.5)/static_cast<double>(fade));
            return t*t*(3.0-2.0*t);
        };
        for(auto i=first;i<end;++i){
            if(!grid.voiced[i])continue;
            const auto amount=(voicedLeft?ease(i-first):1.0)*(voicedRight?ease(end-1-i):1.0);
            grid.ratios[i]*=static_cast<float>(std::pow(2.0,span.semitones*amount/12.0));
        }
    }
    auto unsmoothed=std::vector<float>{};
    for(const auto& item:instance.segment_overrides){
        if(item.parameter!=PitchSegmentParameter::transition)continue;
        if(!valid_segment_override(item,source_frames))
            throw std::invalid_argument("Invalid MR Pitch note transition");
        const auto boundary=item.domain_begin+(item.domain_end-item.domain_begin)/2;
        const auto reach=boundary-item.domain_begin;
        if(reach<hop)continue;
        const bool sharpen=item.value<0.0;
        const auto requestedWidth=(sharpen?1.0:item.value)*static_cast<double>(reach);
        const auto strength=sharpen?-item.value:std::min(1.0,requestedWidth/hop);
        const auto width=std::max(static_cast<Sample>(hop),static_cast<Sample>(std::llround(requestedWidth)));
        auto left=grid.voiced.size();
        std::size_t end{};
        visit(boundary-width,boundary+width,[&](std::size_t i){left=std::min(left,i);end=i+1;});
        const auto middle=static_cast<std::size_t>(std::max(Sample{0},(boundary+hop/2-1)/hop));
        if(middle<=left||middle>=end||!grid.voiced[middle-1]||!grid.voiced[middle])continue;
        auto first=middle-1;
        while(first>left&&grid.voiced[first-1])--first;
        auto last=middle+1;
        while(last<end&&grid.voiced[last])++last;
        if(unsmoothed.empty())unsmoothed=grid.ratios;
        // Smooth the step in the corrected F0 with a local additive ramp.
        // Leave the recorded fluctuations in each pitch contour in place.
        const auto leftPitch=grid.f0[middle-1]*unsmoothed[middle-1];
        const auto rightPitch=grid.f0[middle]*unsmoothed[middle];
        const auto interval=12.0*std::log2(static_cast<double>(rightPitch)/leftPitch);
        const auto smooth=[](double t){return t*t*(3.0-2.0*t);};
        for(auto i=first;i<last;++i){
            const auto center=static_cast<Sample>(i)*hop+hop/2;
            if(center<item.begin||center>=item.end)continue;
            const auto distance=static_cast<double>(center-boundary);
            const auto span=distance<0?middle-first:last-middle;
            const auto steps=distance<0?middle-i-1:i-middle;
            const auto progress=static_cast<double>(steps)/static_cast<double>(std::max<std::size_t>(1,span-1));
            const auto weight=strength*(1.0-smooth(progress));
            double delta=(distance<0?1.0:-1.0)*.5*interval;
            if(sharpen){
                // Pull the approaching pitches towards the interior of
                // their own notes. This shortens an existing glide without
                // overshooting an already sharp step.
                const auto reference=distance<0?first:last-1;
                const auto sidePitch=grid.f0[reference]*unsmoothed[reference];
                const auto localPitch=grid.f0[i]*unsmoothed[i];
                delta=12.0*std::log2(static_cast<double>(sidePitch)/localPitch);
            }
            delta*=weight;
            grid.ratios[i]*=static_cast<float>(std::exp2(delta/12.0));
        }
    }
    return grid;
}

struct FrameRange {
    int start{}, end{};
    bool operator==(const FrameRange&) const = default;
};
struct RenderRegion {
    FrameRange context;
    std::vector<FrameRange> commits;
    bool operator==(const RenderRegion&) const = default;
};

// PitchNet separates the render context from the committed waveform. For
// immutable edit-state keys we form deterministic connected render regions
// from all active edits, then reuse only exactly unchanged regions. This
// prevents edit ordering or cache history from changing a project's sound.
std::vector<RenderRegion> render_regions(const PitchInstance& instance, const PitchGrid& grid) {
    constexpr int transition_reach = 5; // upstream kPitchTransitionReachFrames
    const int total = static_cast<int>(grid.voiced.size());
    std::vector<RenderRegion> result;
    const auto add=[&](Sample begin,Sample end){
        const int dirtyStart = static_cast<int>(begin / grid.hop);
        const int dirtyEnd = static_cast<int>((end + grid.hop - 1) / grid.hop);
        FrameRange commit{std::max(0, dirtyStart - transition_reach),
                          std::min(total, dirtyEnd + transition_reach)};
        // PSOLA's phase drift after a shifted note ends at the voiced-run
        // boundary, not the note boundary (upstream collectCommitFrameRanges).
        while (commit.end < total && grid.voiced[static_cast<std::size_t>(commit.end)]) ++commit.end;
        const auto [contextStart, contextEnd] = pitch_incremental::synthesis_range(grid.voiced, commit.start, commit.end);
        result.push_back({{contextStart, contextEnd}, {commit}});
    };
    for(const auto& edit:instance.edits)if(pitch::affects_audio(edit))add(edit.begin,edit.end);
    for(const auto& span:instance.segment_shifts)add(span.begin,span.end);
    const auto inherited=std::any_of(instance.edits.begin(),instance.edits.end(),pitch::affects_audio);
    for(const auto& span:instance.segment_overrides)
        if(inherited||pitch::segment_override_affects_audio(span))add(span.begin,span.end);
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.context.start < b.context.start;
    });
    std::vector<RenderRegion> merged;
    for (auto& region : result) {
        if (merged.empty() || region.context.start > merged.back().context.end) {
            merged.push_back(std::move(region));
        } else {
            auto& tail = merged.back();
            tail.context.end = std::max(tail.context.end, region.context.end);
            tail.commits.insert(tail.commits.end(), region.commits.begin(), region.commits.end());
        }
    }
    for (auto& region : merged) {
        std::sort(region.commits.begin(), region.commits.end(), [](auto a, auto b) { return a.start < b.start; });
        std::vector<FrameRange> commits;
        for (const auto& range : region.commits) {
            if (commits.empty() || range.start > commits.back().end) commits.push_back(range);
            else commits.back().end = std::max(commits.back().end, range.end);
        }
        region.commits = std::move(commits);
    }
    return merged;
}

struct PreviousPitchRender {
    PitchInstance instance;
    std::shared_ptr<const audio::StretchCache> cache;
    std::shared_ptr<const std::vector<std::uint8_t>> labels;
};

bool reusable_region(const RenderRegion& region, const PitchGrid& grid,
                     const std::vector<RenderRegion>& old, const PitchGrid& oldGrid) {
    if (grid.hop != oldGrid.hop || grid.ratios.size() != oldGrid.ratios.size()) return false;
    const auto found = std::find(old.begin(), old.end(), region);
    if(found==old.end()||!std::equal(grid.ratios.begin()+region.context.start,
        grid.ratios.begin()+region.context.end,oldGrid.ratios.begin()+region.context.start))return false;
    if(!grid.drawn_dry.empty()||!oldGrid.drawn_dry.empty())
        for(int frame=region.context.start;frame<region.context.end;++frame)
            if(grid.keeps_dry(frame)!=oldGrid.keeps_dry(frame))return false;
    return true;
}

std::vector<float> render_region(const audio::AudioData& source, const PitchGrid& grid,
                   const RenderRegion& region, const std::vector<std::uint8_t>& labels,
                   std::uint32_t channel, std::stop_token stop,
                   const std::shared_ptr<std::atomic<bool>>& cancel, PitchRenderStats* stats) {
    const int hop = grid.hop;
    const int totalSamples = static_cast<int>(source.frames());
    const int startSample = region.context.start * hop;
    const int renderFrames = region.context.end - region.context.start;
    const int count = std::min(renderFrames * hop, totalSamples - startSample);
    if (count <= 0) return {};
    const int context = scale_44100(4096, source.sample_rate);
    const int sourceStart = std::max(0, startSample - context);
    const int sourceEnd = std::min(totalSamples, region.context.end * hop + context);
    DspSynthesisRequest request;
    const auto readStart=stats?DiagnosticClock::now():DiagnosticClock::time_point{};
    request.source=read_channel(source,channel,stop,sourceStart,sourceEnd);
    if(stats)stats->source_copy_ms+=diagnostic_elapsed_ms(readStart);
    request.sourceStartSample = sourceStart;
    request.sourceFrame.resize(static_cast<std::size_t>(renderFrames));
    for (int i = 0; i < renderFrames; ++i)
        request.sourceFrame[static_cast<std::size_t>(i)] = static_cast<double>(region.context.start + i);
    request.pitchRatio.assign(grid.ratios.begin() + region.context.start, grid.ratios.begin() + region.context.end);
    request.sourceF0 = grid.f0;
    request.sourceVoiced = grid.voiced;
    request.hopSize = hop;
    request.numOutputFrames = renderFrames;
    request.sampleRate = static_cast<int>(source.sample_rate);
    request.preserveFormants = true;
    const auto rendered = PsolaSynthesizer::render(request, cancel);
    if (cancel->load(std::memory_order_acquire)) throw std::runtime_error("PitchNet render cancelled");
    if (rendered.size() < static_cast<std::size_t>(count))
        throw std::runtime_error("PitchNet PSOLA returned an incomplete regional render");

    const auto mask = pitch_incremental::blend_mask(grid.voiced, labels, region.context.start,
        region.context.end, hop, scale_44100(256, source.sample_rate));
    const auto* existing = request.source.data() + (startSample-sourceStart);
    std::vector<float> target(static_cast<std::size_t>(count));
    for (int s = 0; s < count; ++s) {
        const auto i = static_cast<std::size_t>(s);
        const float b = mask[i];
        target[i] = b * rendered[i] + (1.0f - b) * existing[s];
    }

    // Adapt upstream commit: align only voiced joins, choose the splice
    // centre using the full overlap, combine overlapping commit masks.
    const int nominalFade = scale_44100(512, source.sample_rate);
    const int nominalSearch = scale_44100(128, source.sample_rate);
    const int maxLag = scale_44100(commitphase::kMaxLagSamples, source.sample_rate);
    std::vector<float> commitMask(static_cast<std::size_t>(count), 0.0f);
    auto aligned = target;
    const auto smoothstep = [](float t) {
        t = std::clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t);
    };
    const auto voicedJoin = [&](int frame) {
        return frame > 0 && frame < static_cast<int>(grid.voiced.size()) &&
               grid.voiced[static_cast<std::size_t>(frame-1)] && grid.voiced[static_cast<std::size_t>(frame)];
    };
    for (const auto& range : region.commits) {
        if (cancel->load(std::memory_order_acquire)) throw std::runtime_error("PitchNet render cancelled");
        const int bodyStart = (range.start - region.context.start) * hop;
        const int bodyEnd = std::min(count, (range.end - region.context.start) * hop);
        const int body = bodyEnd - bodyStart;
        if (body <= 0) continue;
        const int fadeHalf = std::min(nominalFade, std::max(1, body / 4));
        const int search = std::min(nominalSearch, std::max(0, body / 2 - fadeHalf));
        const bool fadeLeft = range.start > 0;
        const bool fadeRight = range.end * hop < totalSamples;
        const auto alignment = commitphase::findAlignment(existing, target.data(), count,
            fadeLeft && voicedJoin(range.start) ? bodyStart : -1,
            fadeRight && voicedJoin(range.end) ? bodyEnd : -1, fadeHalf, maxLag);
        auto rangeRender = target;
        if (!alignment.isIdentity())
            commitphase::writeAligned(target, alignment, bodyStart, bodyEnd,
                bodyStart - fadeHalf - search, bodyEnd + fadeHalf + search, rangeRender);
        const int left = fadeLeft ? pitch_incremental::findBestCommitSpliceCenter(existing,
            rangeRender, bodyStart, search, fadeHalf) : bodyStart;
        const int right = fadeRight ? pitch_incremental::findBestCommitSpliceCenter(existing,
            rangeRender, bodyEnd, search, fadeHalf) : bodyEnd;
        const int first = std::max(0, fadeLeft ? left - fadeHalf : bodyStart);
        const int last = std::min(count, fadeRight ? right + fadeHalf : bodyEnd);
        for (int s = first; s < last; ++s) {
            const float l = fadeLeft && s < left + fadeHalf
                ? smoothstep(static_cast<float>(s - left + fadeHalf) / static_cast<float>(2 * fadeHalf)) : 1.0f;
            const float r = fadeRight && s >= right - fadeHalf
                ? smoothstep(static_cast<float>(right + fadeHalf - s) / static_cast<float>(2 * fadeHalf)) : 1.0f;
            const float blend = std::min(l, r);
            const auto i = static_cast<std::size_t>(s);
            if (blend > commitMask[i]) aligned[i] = rangeRender[i];
            commitMask[i] = std::max(commitMask[i], blend);
        }
    }
    std::vector<float> output(existing,existing+count);
    for (int s = 0; s < count; ++s) {
        const auto i = static_cast<std::size_t>(s);
        if (commitMask[i] <= 0.0f) continue;
        auto wet=commitMask[i];
        if(!grid.drawn_dry.empty()){
            const auto frame=static_cast<std::size_t>(region.context.start+s/hop);
            if(grid.keeps_dry(frame))continue;
            // A short fade on the voiced side avoids a sample discontinuity
            // while every sample inside the drawn note's unvoiced gap stays dry.
            const auto position=static_cast<float>(s%hop)/hop;
            if(frame>0&&grid.keeps_dry(frame-1))wet*=smoothstep(position);
            if(grid.keeps_dry(frame+1))wet*=smoothstep(1.0f-position);
        }
        output[i] = existing[s] + wet * (aligned[i] - existing[s]);
    }
    return output;
}

using Regions=std::vector<std::shared_ptr<const audio::PcmRegion>>;
bool current_previous(const audio::AudioData& source,const PitchInstance& instance,
                      const PreviousPitchRender& previous){
    return previous.instance.timing.empty()&&previous.instance.tone.empty()&&previous.cache&&previous.cache->source_current()&&
        previous.instance.analysis==instance.analysis&&
        previous.cache->data->channels==source.channels&&
        previous.cache->data->sample_rate==source.sample_rate&&
        previous.cache->data->frames()==source.frames();
}

Regions render_pitch_regions(const audio::AudioData& source,
                             const PitchInstance& instance,
                             const pitch::Analysis& analysis,
                             const PreviousPitchRender& previous,
                             std::shared_ptr<const std::vector<std::uint8_t>>& labels,
                             PitchRenderStats* stats,std::stop_token stop,
                             std::function<void(float)> progress) {
    const auto grid=make_pitch_grid(source.frames(), source.sample_rate, analysis, instance);
    const auto regions=render_regions(instance,grid);
    const auto frames=source.frames();
    const bool previousValid=current_previous(source,instance,previous);
    std::vector<bool> reuse(regions.size(),false);
    if(previousValid){
        const auto oldGrid=make_pitch_grid(source.frames(), source.sample_rate, analysis, previous.instance);
        const auto old=render_regions(previous.instance,oldGrid);
        for(std::size_t i=0;i<regions.size();++i)
            reuse[i]=reusable_region(regions[i],grid,old,oldGrid);
    }
    if(!labels||labels->size()!=grid.voiced.size()){
        const auto mono=read_mono(source,stop);
        const std::vector<bool> voiced(grid.voiced.begin(),grid.voiced.end());
        labels=std::make_shared<const std::vector<std::uint8_t>>(breathsibilance::detect(
            mono.data(),static_cast<int>(mono.size()),source.sample_rate,grid.hop,
            static_cast<int>(grid.voiced.size()),voiced));
    }
    auto cancel=std::make_shared<std::atomic<bool>>(false);
    std::stop_callback stop_callback(stop,[cancel]{cancel->store(true,std::memory_order_release);});
    Regions output;
    output.reserve(regions.size());
    if(stats)stats->source_frames=frames;
    for(std::size_t i=0;i<regions.size();++i){
        if(stop.stop_requested())throw std::runtime_error("PitchNet render cancelled");
        const auto& region=regions[i];
        const auto begin=static_cast<Sample>(region.context.start)*grid.hop;
        const auto end=std::min(frames,static_cast<Sample>(region.context.end)*grid.hop);
        const auto count=end-begin;
        if(count<=0)continue;
        if(reuse[i]&&previous.cache->data->file){
            const auto& old=previous.cache->data->file->replacements;
            const auto found=std::find_if(old.begin(),old.end(),[&](const auto& block){
                return block->first==begin&&block->samples.size()==static_cast<std::size_t>(count)*source.channels;
            });
            if(found!=old.end()){
                output.push_back(*found); // unchanged PCM is shared, not copied
                if(stats){stats->reused_frames+=count;++stats->reused_regions;++stats->shared_regions;}
                if(progress)progress(static_cast<float>(i+1)/static_cast<float>(regions.size()));
                continue;
            }
            // No matching immutable block (legacy/nonregional data).
            reuse[i]=false;
        }
        auto block=std::make_shared<audio::PcmRegion>();
        block->first=begin;
        block->samples.resize(static_cast<std::size_t>(count)*source.channels);
        for(std::uint32_t channel=0;channel<source.channels;++channel){
            if(stop.stop_requested())throw std::runtime_error("PitchNet render cancelled");
            const auto regionStart=stats?DiagnosticClock::now():DiagnosticClock::time_point{};
            const auto samples=reuse[i]
                ?read_channel(*previous.cache->data,channel,stop,begin,end)
                :render_region(source,grid,region,*labels,channel,stop,cancel,stats);
            if(stats&&!reuse[i])stats->region_render_ms+=diagnostic_elapsed_ms(regionStart);
            if(samples.size()!=static_cast<std::size_t>(count))
                throw std::runtime_error("PitchNet regional PCM size mismatch");
            for(std::size_t f=0;f<samples.size();++f){
                if(!std::isfinite(samples[f]))throw std::runtime_error("Non-finite PitchNet regional PCM");
                block->samples[f*source.channels+channel]=samples[f];
            }
        }
        if(stats){
            if(reuse[i]){stats->reused_frames+=count;++stats->reused_regions;}
            else{stats->synthesized_frames+=count;++stats->synthesized_regions;}
        }
        output.push_back(std::move(block));
        if(progress)progress(static_cast<float>(i+1)/static_cast<float>(regions.size()));
    }
    if(stop.stop_requested())throw std::runtime_error("PitchNet render cancelled");
    return output;
}

Regions render_timing_regions(const audio::AudioData& source, const pitch::Analysis& analysis,
                              const PitchInstance& instance, const Regions& corrected,
                              const std::vector<std::uint8_t>& labels, std::stop_token stop) {
    const auto& timing = instance.timing;
    if (!valid_pitch_timing(timing, source.frames()))
        throw std::invalid_argument("Invalid MR Pitch timing map");
    const auto grid = make_pitch_grid(source.frames(), source.sample_rate, analysis, instance);
    const auto read = [&](Sample first, std::span<float> pcm) {
        if (stop.stop_requested()) throw std::runtime_error("MR Pitch timing cancelled");
        const auto end = first + static_cast<Sample>(pcm.size() / source.channels);
        if (source.file) source.file->read(first, pcm);
        else std::copy_n(source.samples.data() + first * source.channels, pcm.size(), pcm.data());
        for (const auto& region : corrected) {
            const auto begin = std::max(first, region->first);
            const auto last = std::min(end, region->first + static_cast<Sample>(region->samples.size() / source.channels));
            if (begin < last)
                std::copy_n(region->samples.data() + (begin - region->first) * source.channels,
                            (last - begin) * source.channels, pcm.data() + (begin - first) * source.channels);
            if (region->first >= end) break;
        }
    };
    enum class RunKind { protected_audio, voiced, quiet };
    struct Run {
        Sample first{}, end{}, output{}, length{};
        RunKind kind{};
        bool synthesize{};
        Sample output_end() const { return output + length; }
    };
    const auto hop = grid.hop;
    const auto frames = source.frames();
    const auto frame_count = static_cast<int>(grid.voiced.size());
    const auto is_noise = [&](int frame) {
        return breathsibilance::isNoise(breathsibilance::labelAt(labels, frame));
    };
    // PitchNet NoteTimeMap bridges up to two missed pitch frames inside a
    // vowel, unless the detector marked a breath/sibilant there.
    auto vowel = grid.voiced;
    for (int i = 0, last = -1; i < frame_count; ++i) {
        if (!grid.voiced[i] || is_noise(i)) {
            vowel[i] = 0;
            continue;
        }
        if (last >= 0 && i - last <= 3 &&
            std::none_of(labels.begin() + last + 1, labels.begin() + i,
                         [](auto label) { return breathsibilance::isNoise(label); }))
            std::fill(vowel.begin() + last + 1, vowel.begin() + i, std::uint8_t{1});
        last = i;
    }
    for (int i = 0; i < frame_count;) {
        if (!vowel[i]) { ++i; continue; }
        const int first = i++;
        while (i < frame_count && vowel[i]) ++i;
        if (i - first < 3) std::fill(vowel.begin() + first, vowel.begin() + i, std::uint8_t{0});
    }

    std::vector<Run> map;
    std::vector<float> probe(static_cast<std::size_t>(hop) * source.channels);
    for (std::size_t i = 1; i < timing.size(); ++i) {
        const auto& left = timing[i - 1];
        const auto& right = timing[i];
        const auto delta = (right.output - left.output) - (right.source - left.source);
        if (delta == 0) {
            map.push_back({left.source, right.source, left.output,
                           right.source - left.source, RunKind::protected_audio, false});
            continue;
        }
        const auto begin = map.size();
        Sample voiced{}, quiet{};
        for (auto first = left.source; first < right.source;) {
            const auto frame = static_cast<int>(first / hop);
            const auto end = std::min(right.source, (static_cast<Sample>(frame) + 1) * hop);
            auto kind = RunKind::protected_audio;
            if (vowel[frame]) kind = RunKind::voiced;
            else if (!is_noise(frame)) {
                auto pcm = std::span<float>(probe).first(static_cast<std::size_t>(end - first) * source.channels);
                read(first, pcm);
                if (std::all_of(pcm.begin(), pcm.end(), [](float x) { return std::abs(x) < .001f; }))
                    kind = RunKind::quiet;
            }
            if (map.size() > begin && map.back().kind == kind) map.back().end = end;
            else map.push_back({first, end, 0, 0, kind, false});
            if (kind == RunKind::voiced) voiced += end - first;
            if (kind == RunKind::quiet) quiet += end - first;
            first = end;
        }
        const auto scalable = voiced ? voiced : quiet;
        const auto kind = voiced ? RunKind::voiced : RunKind::quiet;
        // MR Studio keeps protected audio at full length even when a gesture
        // would squeeze the vowel past PitchNet Classic's 30% floor.
        if (scalable == 0 || scalable + delta < std::max(Sample{1}, (voiced * 3 + 9) / 10))
            throw PitchTimingCapacityError("MR Pitch timing needs more voiced audio to preserve consonants and breaths");
        Sample consumed{}, written{}, output = left.output;
        for (auto j = begin; j < map.size(); ++j) {
            auto& run = map[j];
            run.output = output;
            run.length = run.end - run.first;
            if (run.kind == kind) {
                consumed += run.length;
                const auto next = static_cast<Sample>(std::llround(
                    static_cast<double>(consumed) * (scalable + delta) / scalable));
                run.length = next - written;
                written = next;
                run.synthesize = run.kind == RunKind::voiced && run.length > 0;
            }
            output += run.length;
        }
    }

    // Before returning to unchanged PCM on the right, follow the continuous
    // vowel to its end (PitchNet Classic's voicedRunEnd). This keeps the edit
    // boundary inside the same synthesis pass when a note ends mid-vowel.
    for (std::size_t i = 1; i < map.size(); ++i) {
        const auto& preceding = map[i - 1];
        auto& next = map[i];
        if (!preceding.synthesize || next.synthesize ||
            next.kind != RunKind::protected_audio || next.length != next.end - next.first ||
            next.output != next.first ||
            next.first == 0 || !vowel[(next.first - 1) / hop]) continue;
        auto edge = next.first;
        while (edge < next.end && vowel[edge / hop])
            edge = std::min(next.end, (edge / hop + 1) * hop);
        if (edge == next.first) continue;
        const auto length = edge - next.first;
        const Run rest{edge, next.end, next.output + length, next.length - length, next.kind, false};
        next.end = edge;
        next.length = length;
        next.synthesize = true;
        if (rest.length) map.insert(map.begin() + i + 1, rest);
    }

    const auto source_at = [&](double output) {
        const auto it = std::upper_bound(map.begin(), map.end(), output,
            [](double sample, const Run& run) { return sample < run.output_end(); });
        if (it == map.end()) return static_cast<double>(frames);
        return it->first + (output - it->output) * (it->end - it->first) / it->length;
    };

    // The dry reference copies protected PCM from its *new* position on the
    // time map. Pitch-only PCM is retained for material outside the synthesis
    // and for frames that play at the recorded duration.
    Regions result;
    std::vector<std::shared_ptr<audio::PcmRegion>> rendered_runs(map.size());
    for (std::size_t i = 0; i < map.size(); ++i) {
        const auto& run = map[i];
        if (!run.length) continue;
        if (run.output == run.first && run.length == run.end - run.first &&
            !run.synthesize &&
            std::none_of(corrected.begin(), corrected.end(), [&](const auto& region) {
                return region->first < run.end &&
                       region->first + static_cast<Sample>(region->samples.size() / source.channels) > run.first;
            })) continue;
        auto block = std::make_shared<audio::PcmRegion>();
        block->first = run.output;
        block->samples.resize(static_cast<std::size_t>(run.length) * source.channels);
        if (!run.synthesize) {
            const auto copy = std::min(run.length, run.end - run.first);
            read(run.first, std::span<float>(block->samples).first(static_cast<std::size_t>(copy) * source.channels));
        }
        rendered_runs[i] = block;
        result.push_back(std::move(block));
    }

    const auto cancel = std::make_shared<std::atomic<bool>>(false);
    std::stop_callback stop_callback(stop, [cancel] { cancel->store(true, std::memory_order_release); });
    const auto margin = scale_44100(4096, source.sample_rate);
    const auto nominal_fade = scale_44100(512, source.sample_rate);
    const auto max_lag = scale_44100(commitphase::kMaxLagSamples, source.sample_rate);
    for (std::size_t first = 0; first < map.size();) {
        if (!map[first].synthesize) { ++first; continue; }
        // Render nearby vowel runs together, including the adjoining syllables
        // as context. There is only one PSOLA pass over each covered range.
        auto last = first;
        for (auto next = first + 1; next < map.size(); ++next) {
            if (map[next].output - map[last].output_end() > 2 * margin) break;
            if (map[next].synthesize) last = next;
        }
        const auto begin = std::max(Sample{0}, map[first].output - margin) / hop;
        const auto end = (std::min(frames, map[last].output_end() + margin) + hop - 1) / hop;
        const auto source_begin = std::max(Sample{0}, static_cast<Sample>(source_at(static_cast<double>(begin * hop))) - margin);
        const auto source_end = std::min(frames, static_cast<Sample>(std::ceil(source_at(static_cast<double>(end * hop)))) + margin);
        DspSynthesisRequest request;
        request.sourceStartSample = static_cast<int>(source_begin);
        request.sourceF0 = grid.f0;
        request.sourceVoiced = vowel;
        request.hopSize = hop;
        request.numOutputFrames = static_cast<int>(end - begin);
        request.sampleRate = static_cast<int>(source.sample_rate);
        for (auto frame = begin; frame < end; ++frame) {
            const double mapped = source_at(std::min(frames - .5, (frame + .5) * hop)) / hop - .5;
            request.sourceFrame.push_back(mapped);
            request.pitchRatio.push_back(dspSynthesis::samplePitchRatio(grid.ratios, mapped, frame_count));
        }
        std::vector<std::vector<float>> channels;
        for (std::uint32_t ch = 0; ch < source.channels; ++ch) {
            request.source = read_channel(source, ch, stop, source_begin, source_end);
            auto pcm = PsolaSynthesizer::render(request, cancel);
            if (stop.stop_requested()) throw std::runtime_error("MR Pitch timing cancelled");
            if (pcm.size() != static_cast<std::size_t>((end - begin) * hop))
                throw std::runtime_error("PitchNet PSOLA returned an incomplete timing render");
            channels.push_back(std::move(pcm));
        }
        for (auto i = first; i <= last;) {
            if (!map[i].synthesize) { ++i; continue; }
            auto j = i;
            // Keep a single waveform across adjacent retimed vowels, including
            // an edited boundary between two adjoining notes.
            while (j < last && map[j + 1].synthesize) ++j;
            const auto from = static_cast<int>(map[i].output - begin * hop);
            const auto to = static_cast<int>(map[j].output_end() - begin * hop);
            const auto fade = static_cast<int>(std::min({static_cast<Sample>(nominal_fade),
                static_cast<Sample>((to - from) / 4), map[i].end - map[i].first, map[j].end - map[j].first}));
            std::vector<float> dry_left(static_cast<std::size_t>(fade) * source.channels);
            std::vector<float> dry_right(dry_left.size());
            if (fade > 0) {
                read(map[i].first, dry_left);
                read(map[j].end - fade, dry_right);
            }

            // Compare against the recorded edges and apply one phase alignment
            // to the entire span. Never unwind a phase shift inside a fade.
            std::vector<float> reference(channels.front().size());
            for (int n = 0; n < fade; ++n) {
                reference[from + n] = dry_left[static_cast<std::size_t>(n) * source.channels];
                reference[to - fade + n] = dry_right[static_cast<std::size_t>(n) * source.channels];
            }
            const auto alignment = commitphase::findAlignment(
                reference.data(), channels.front().data(), static_cast<int>(reference.size()),
                fade > 1 ? from + fade / 2 : -1, fade > 1 ? to - fade / 2 : -1,
                fade / 2, max_lag);
            for (std::uint32_t ch = 0; ch < source.channels; ++ch) {
                auto aligned = channels[ch];
                if (!alignment.isIdentity())
                    commitphase::writeAligned(channels[ch], alignment, from, to, from, to, aligned);
                for (auto k = i; k <= j; ++k) {
                    auto& block = *rendered_runs[k];
                    const auto start = static_cast<int>(block.first - begin * hop);
                    for (int n = 0; n < map[k].length; ++n) {
                        const int pos = start + n;
                        auto value = aligned[pos];
                        const int left = pos - from;
                        const int right = to - 1 - pos;
                        if (std::min(left, right) < fade) {
                            const bool at_start = left < right;
                            const float t = static_cast<float>(std::min(left, right)) / fade;
                            const float weight = t * t * (3.f - 2.f * t);
                            const auto& dry = at_start ? dry_left : dry_right;
                            const auto index = at_start ? left : fade - 1 - right;
                            value = std::lerp(dry[static_cast<std::size_t>(index) * source.channels + ch],
                                              value, weight);
                        }
                        block.samples[static_cast<std::size_t>(n) * source.channels + ch] = value;
                    }
                }
            }
            i = j + 1;
        }
        first = last + 1;
    }
    return result;
}

std::shared_ptr<const audio::StretchCache> make_regional_cache(
    std::shared_ptr<const audio::AudioData> source,Regions regions,
    const PreviousPitchRender& previous,bool previousValid,
    const audio::StretchSourceFingerprint& fingerprint,std::stop_token stop,
    PitchRenderStats* stats){
    auto cancelled=std::make_shared<std::atomic<bool>>(false);
    std::stop_callback callback(stop,[cancelled]{cancelled->store(true,std::memory_order_release);});
    auto data=std::make_shared<audio::AudioData>();
    data->sample_rate=source->sample_rate;
    data->channels=source->channels;
    std::uintmax_t bytes{};
    for(const auto& region:regions)bytes+=region->samples.size()*sizeof(float);
    if(source->file){
        auto virtualFile=std::make_shared<audio::WavFile>(*source->file);
        virtualFile->replacements=std::move(regions);
        data->file=std::move(virtualFile);
        data->validate();
        const bool warm=previousValid&&previous.cache->data->file;
        // First preparation can use the dry peaks; subsequent edits copy the
        // small immutable peak hierarchy and read only changed/removed regions.
        audio::Waveform waveform=warm?previous.cache->waveform:audio::Waveform(*source,cancelled);
        const Regions empty;
        const auto& old=warm?previous.cache->data->file->replacements:empty;
        const auto& next=data->file->replacements;
        std::vector<std::pair<Sample,Sample>> dirty;
        const auto add=[&](const auto& region){
            dirty.emplace_back(region->first,region->first+
                static_cast<Sample>(region->samples.size()/source->channels));
        };
        for(const auto& region:old)if(std::find(next.begin(),next.end(),region)==next.end())add(region);
        for(const auto& region:next)if(std::find(old.begin(),old.end(),region)==old.end())add(region);
        waveform.replace_regions(*data,dirty,cancelled);
        if(stats)stats->regional_waveform_update=warm;
        if(stop.stop_requested())throw std::runtime_error("PitchNet preparation cancelled");
        return std::make_shared<audio::StretchCache>(audio::StretchCache{
            std::move(source),std::move(data),std::move(waveform),bytes,fingerprint.time,fingerprint.bytes});
    }
    // Synthetic/in-memory callers have no file backing. Keep their original
    // contiguous AudioData contract; real Studio clip preparation always
    // opens the source file with preload_bytes=0.
    data->samples=source->samples;
    for(const auto& region:regions)
        std::copy(region->samples.begin(),region->samples.end(),
            data->samples.begin()+static_cast<std::ptrdiff_t>(region->first*source->channels));
    audio::Waveform waveform(*data,cancelled);
    if(stop.stop_requested())throw std::runtime_error("PitchNet preparation cancelled");
    const auto memoryBytes=static_cast<std::uintmax_t>(data->samples.size())*sizeof(float);
    return std::make_shared<audio::StretchCache>(audio::StretchCache{
        std::move(source),std::move(data),std::move(waveform),memoryBytes,fingerprint.time,fingerprint.bytes});
}

} // namespace

namespace tone {
void restore(Edit& edit, Restore field) {
    if (field == Restore::formant || field == Restore::all) edit.formant = 0;
    if (field == Restore::level || field == Restore::all) edit.level_db = 0;
    if (field == Restore::balance || field == Restore::all) edit.balance = 0;
}

static Map from_grid(const pitch::Analysis& analysis, PitchGrid grid,
                     std::vector<std::uint8_t> labels) {
    const auto& key = analysis.key;
    const auto hop = grid.hop;
    const auto count = static_cast<int>(grid.voiced.size());
    Map result;
    result.key = key;
    result.hop = hop;
    result.labels = std::move(labels);
    result.target_hz = std::move(grid.f0);
    for (std::size_t i = 0; i < result.target_hz.size(); ++i)
        result.target_hz[i] *= grid.ratios[i];

    // Adapt PitchNet BreathNotes::place to native source intervals. Cluster
    // adjacent noise only inside the same gap. Never invent a pitched note.
    const auto& notes = analysis.notes;
    for (const auto& note : notes) result.notes.push_back({note.begin,note.end});
    const auto noise = [&](int i) {
        return breathsibilance::isNoise(breathsibilance::labelAt(result.labels, i));
    };
    for (std::size_t n = 0; n <= notes.size() && !notes.empty(); ++n) {
        const auto start = n ? notes[n-1].end : Sample{};
        const auto end = n < notes.size() ? notes[n].begin : key.source_frames;
        const int limit = std::min(count, static_cast<int>((end + hop - 1) / hop));
        for (int i = static_cast<int>((start + hop - 1) / hop); i < limit;) {
            if (!noise(i)) { ++i; continue; }
            const auto first = i;
            int last = i;
            bool breath = false;
            while (i < limit && i - last <= 5) {
                if (noise(i)) {
                    breath |= breathsibilance::labelAt(result.labels, i) == breathsibilance::Breath;
                    last = i;
                }
                ++i;
            }
            if (last - first + 1 < 3) continue;
            const Span span{std::max<Sample>(start, first * hop - hop / 2),
                            std::min<Sample>(end, (last + 1) * hop - hop / 2)};
            if (breath) result.outside.push_back({span, std::nullopt});
            else {
                const auto left = n ? first * hop - start : key.source_frames + hop * 5;
                const auto right = n < notes.size() ? end - (last + 1) * hop : key.source_frames + hop * 5;
                if (std::min(left, right) > 4 * hop) continue;
                const auto& owner = notes[right <= left ? n : n-1];
                result.outside.push_back({span, Span{owner.begin,owner.end}});
            }
        }
    }
    return result;
}

Map analyse(const std::vector<float>& mono, const pitch::Analysis& analysis,
            const PitchInstance& instance, std::stop_token stop) {
    const auto& key = analysis.key;
    if (instance.analysis != key || key.source_frames != static_cast<Sample>(mono.size()) ||
        mono.empty() || !key.sample_rate || mono.size() > static_cast<std::size_t>(INT_MAX / 2))
        throw std::invalid_argument("Invalid MR Pitch tone analysis");
    if (stop.stop_requested()) throw std::runtime_error("Tone analysis cancelled");
    auto grid = make_pitch_grid(key.source_frames, key.sample_rate, analysis, instance);
    const int hop = grid.hop;
    const auto count = static_cast<int>(grid.voiced.size());
    const std::vector<bool> voiced(grid.voiced.begin(), grid.voiced.end());
    auto labels = breathsibilance::detect(mono.data(), static_cast<int>(mono.size()),
        static_cast<int>(key.sample_rate), hop, count, voiced);
    if (stop.stop_requested()) throw std::runtime_error("Tone analysis cancelled");
    return from_grid(analysis,std::move(grid),std::move(labels));
}

std::vector<Span> independent_breaths(const audio::AudioData& source,const pitch::Analysis& analysis,
                                      const PitchInstance& instance,std::stop_token stop) {
    if(source.frames()!=analysis.key.source_frames||source.sample_rate!=analysis.key.sample_rate||!source.channels)
        throw std::invalid_argument("Invalid MR Pitch breath source");
    const auto map=analyse(read_mono(source,stop),analysis,instance,stop);
    std::vector<Span> ranges;
    for(const auto& event:map.outside)if(!event.owner)ranges.push_back(event.range);
    return ranges;
}

static void coalesce(std::vector<Span>& spans) {
        std::sort(spans.begin(),spans.end(),[](Span a, Span b){return a.begin<b.begin;});
        std::size_t count = 0;
        for (const auto span : spans) {
            if (span.begin == span.end) continue;
            if (count && span.begin <= spans[count-1].end)
                spans[count-1].end = std::max(spans[count-1].end,span.end);
            else spans[count++] = span;
        }
        spans.resize(count);
}

static std::vector<float> render_channel(const std::vector<float>& input, const Map& map,
                          const std::vector<PitchTimingAnchor>& timing,
                          const std::vector<Edit>& edits, std::stop_token stop, std::vector<Span>& affected) {
    if (stop.stop_requested()) throw std::runtime_error("Tone render cancelled");
    const auto hop = map.hop;
    if (hop <= 0 || hop > 65536 || !map.key.sample_rate || input.empty() ||
        static_cast<Sample>(input.size()) != map.key.source_frames ||
        input.size() > static_cast<std::size_t>(INT_MAX / 2) ||
        map.target_hz.size() != (input.size() + hop - 1) / hop ||
        map.labels.size() != map.target_hz.size() || !valid_pitch_timing(timing,map.key.source_frames))
        throw std::invalid_argument("Invalid MR Pitch tone map");
    const int size = static_cast<int>(input.size());
    const auto out = [&](Sample s) { return static_cast<int>(pitch::timing_output_sample(timing,s)); };
    std::vector<NoteGainCurve::Region> gains;
    std::vector<Span> shifted;
    std::vector<float> shifts(map.target_hz.size());
    auto add = [&](Span span, float db) {
        if (db != 0 && span.end > span.begin)
            gains.push_back({out(span.begin),out(span.end),db});
    };
    Sample previous = 0;
    for (const auto& edit : edits) {
        if (stop.stop_requested()) throw std::runtime_error("Tone render cancelled");
        const auto [begin,end] = edit.range;
        if (begin < previous || end <= begin || end > size ||
            !(std::abs(edit.formant) <= 12 && std::abs(edit.balance) <= 1 &&
              edit.level_db >= -60 && edit.level_db <= 24))
            throw std::invalid_argument("Invalid MR Pitch tone edit");
        previous = end;
        if (edit.breath && (edit.formant || edit.balance ||
            std::none_of(map.outside.begin(),map.outside.end(),[&](const Event& e) {
                return !e.owner && e.range == edit.range;
            }))) throw std::invalid_argument("Invalid breath edit");
        if (!edit.level_db && !edit.formant && !edit.balance) continue;
        affected.push_back({out(begin),out(end)});
        if (edit.formant) {
            shifted.push_back(affected.back());
            for (int i = (out(begin)+hop-1)/hop; i*hop < out(end); ++i)
                shifts[static_cast<std::size_t>(i)] = edit.formant;
        }
        // PitchNet ProjectGain: negative cuts noise, positive cuts the rest.
        const float cut = 20.f * std::log10(std::max(.001f,1.f-std::abs(edit.balance)));
        const auto rest = edit.balance > 0 ? cut : 0.f;
        const auto noise = edit.balance < 0 ? cut : 0.f;
        add(edit.range,edit.level_db+rest);
        if (edit.breath) continue;
        if (edit.balance) {
            for (int i = static_cast<int>((begin+hop/2)/hop); i*hop-hop/2 < end; ++i) {
                if (breathsibilance::isNoise(breathsibilance::labelAt(map.labels,i)))
                    add({std::max<Sample>(begin,i*hop-hop/2),std::min<Sample>(end,(i+1)*hop-hop/2)},noise-rest);
            }
        }
        // Source boundaries survive splits: only the half touching a stray
        // consonant owns its gain. Never apply it twice after a merge.
        for (const auto& e : map.outside) {
            if (!e.owner || edit.level_db+noise == 0) continue;
            const auto edge = e.range.end <= e.owner->begin ? e.owner->begin : e.owner->end-1;
            if (edge < begin || edge >= end || (begin <= e.range.begin && end >= e.range.end)) continue;
            affected.push_back({out(e.range.begin),out(e.range.end)});
            add(e.range,edit.level_db+noise);
        }
    }
    if (affected.empty()) return input;
    // Smooth only the outer edges of contiguous selections. A new gain ramp
    // or FFT crossfade at every internal split would make segmentation audible.
    coalesce(affected);
    coalesce(shifted);
    auto output = input;
    const auto fade = [&](Sample i, Span span) {
        return std::min(1.f,static_cast<float>(std::min(i-span.begin,span.end-1-i)) /
            static_cast<float>(std::max(1,hop/4)));
    };
    if (!shifted.empty()) {
        auto hz = map.target_hz;
        for (std::size_t i = 0; i < hz.size(); ++i) {
            const auto src = pitch::timing_source_sample(timing,static_cast<Sample>(i)*hop);
            hz[i] = map.target_hz[std::min(hz.size()-1,static_cast<std::size_t>((src+hop/2)/hop))];
        }
        std::atomic<bool> cancelled{false};
        std::stop_callback cancel(stop,[&]{ cancelled.store(true); });
        auto wet = input;
        if (!formant::process(wet,shifts,hz,hop,static_cast<int>(map.key.sample_rate),&cancelled))
            throw std::runtime_error("Formant render cancelled");
        for (const auto span : shifted)
            for (auto i=span.begin;i<span.end;++i) output[i]=std::lerp(input[i],wet[i],fade(i,span));
    }
    const auto gain = gains.empty() ? std::vector<float>{} : NoteGainCurve::build(gains,0,size,size,hop);
    for (const auto span : affected) {
        for (auto i=span.begin;i<span.end;++i) {
            if ((i & 4095)==0 && stop.stop_requested()) throw std::runtime_error("Tone render cancelled");
            if (!gain.empty()) output[i] *= std::lerp(1.f,gain[i],fade(i,span));
            if (!std::isfinite(output[i]) || (std::abs(output[i])>1 && std::abs(output[i])>std::abs(input[i])))
                throw std::runtime_error("MR Pitch would clip. Reduce Level or Formant Shift.");
        }
    }
    return output;
}

std::vector<float> render(const std::vector<float>& input, const Map& map,
                          const std::vector<PitchTimingAnchor>& timing,
                          const std::vector<Edit>& edits, std::stop_token stop) {
    std::vector<Span> affected;
    return render_channel(input,map,timing,edits,stop,affected);
}

// Keep only the edited intervals in the existing virtual PCM overlay.
// Never feed a previous gain/formant pass into the next synthesis.
static Regions render_regions(const audio::AudioData& source,const pitch::Analysis& analysis,
                              const PitchInstance& instance,const Regions& prepared,
                              const std::vector<std::uint8_t>& labels,std::stop_token stop) {
    const auto map = from_grid(analysis,make_pitch_grid(source.frames(),source.sample_rate,analysis,instance),labels);
    std::vector<std::shared_ptr<audio::PcmRegion>> blocks;
    for (std::uint32_t ch=0;ch<source.channels;++ch) {
        auto input=read_channel(source,ch,stop);
        std::vector<Span> touched;
        for (const auto& region:prepared) {
            const auto n=static_cast<Sample>(region->samples.size()/source.channels);
            for (Sample i=0;i<n;++i) input[region->first+i]=region->samples[i*source.channels+ch];
        }
        const auto wet=render_channel(input,map,instance.timing,instance.tone,stop,touched);
        if (!ch) {
            for (const auto& region:prepared)
                touched.push_back({region->first,region->first+static_cast<Sample>(region->samples.size()/source.channels)});
            coalesce(touched);
            for (const auto span:touched) {
                auto block=std::make_shared<audio::PcmRegion>();
                block->first=span.begin;
                block->samples.resize(static_cast<std::size_t>(span.end-span.begin)*source.channels);
                blocks.push_back(std::move(block));
            }
        }
        for (auto& block:blocks)
            for (std::size_t i=ch;i<block->samples.size();i+=source.channels)
                block->samples[i]=wet[block->first+i/source.channels];
    }
    return Regions(blocks.begin(),blocks.end());
}
} // namespace tone

struct PitchNetProcessor::Impl {
    explicit Impl(std::filesystem::path directory)
        : models_directory(directory.empty() ? default_model_directory() : std::move(directory)) {}

    void ensure_loaded() {
        if (loaded) return;
        juce::String runtime_error;
        if (!OnnxRuntime::initialise(&runtime_error))
            throw std::runtime_error(runtime_error.toStdString());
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

    struct Memo {
        PitchRenderScope scope;
        PitchInstance instance;
        std::uint32_t channels{};
        std::weak_ptr<const audio::StretchCache> cache;
        std::shared_ptr<const std::vector<std::uint8_t>> labels;
    };
    // Weak references: do not retain PCM outside the existing session cache.
    std::mutex memo_mutex;
    std::vector<Memo> memo;
    PreviousPitchRender previous(const PitchAnalysisKey& key, std::uint32_t channels, const PitchRenderScope& scope) {
        std::lock_guard lock(memo_mutex);
        const auto it = std::find_if(memo.begin(), memo.end(), [&](const auto& entry) {
            return entry.scope == scope && entry.instance.analysis == key && entry.channels == channels;
        });
        if (it == memo.end()) return {};
        return {it->instance, it->cache.lock(), it->labels};
    }
    void remember(const PitchRenderScope& scope, const PitchInstance& instance, std::uint32_t channels,
                  const std::shared_ptr<const audio::StretchCache>& cache,
                  std::shared_ptr<const std::vector<std::uint8_t>> labels) {
        std::lock_guard lock(memo_mutex);
        std::erase_if(memo, [&](const auto& entry) {
            return entry.scope.session.stop_requested() ||
                   (entry.scope == scope && entry.instance.analysis == instance.analysis && entry.channels == channels);
        });
        memo.push_back({scope, instance, channels, cache, std::move(labels)});
        if (memo.size() > 8) memo.erase(memo.begin());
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

bool PitchNetProcessor::supports_analysis(const std::string& recipe) {
    return recipe == legacy_recipe || recipe == analysis_recipe();
}

std::string PitchNetProcessor::analysis_recipe() {
    static const auto digest = sha256(
        "MR-Pitch-Analysis-v2|SessionLoops/PitchNet@" + std::string(pitchnet_commit) +
        "|SwiftF0:swift_f0.onnx|SwiftF0:16000Hz/256hop/confidence0.5/fmin46.875/fmax2093.75"
        "|GAME:openvpi/GAME@v1.0.3-small-onnx:sha256=" +
        "00ba0c64115b6b874d9ea4afd3e6cf822abda2a04e52569233b0a044fd40e4e8"
        "|GAME:44100Hz/512hop/D3PM-steps1|PitchNet:OctaveErrorRepair-1.1.0/PCM-veto-40ms-12dB-v1/NoteEdges/BreathSibilance-v1");
    return digest;
}

PitchNetShapeCurve PitchNetProcessor::shape_curve(const pitch::Analysis& analysis,
                                                     const PitchInstance& instance) {
    if (analysis.key != instance.analysis || analysis.key.sample_rate == 0 || analysis.key.source_frames <= 0)
        throw std::invalid_argument("Invalid MR Pitch contour projection");
    auto neutral = instance;
    for (auto& edit : neutral.edits) {
        edit.drift_correction = 0.0;
        edit.contour.left_slope = 0.0;
        edit.contour.right_slope = 0.0;
    }
    for (auto& edit : neutral.segment_overrides)
        if (edit.parameter == PitchSegmentParameter::drift ||
            edit.parameter == PitchSegmentParameter::left_slope ||
            edit.parameter == PitchSegmentParameter::right_slope) edit.value = 0.0;
    std::erase_if(neutral.segment_overrides,[](const auto& edit){return edit.parameter==PitchSegmentParameter::transition;});
    const auto full = make_pitch_grid(analysis.key.source_frames, analysis.key.sample_rate, analysis, instance);
    const auto flat = make_pitch_grid(analysis.key.source_frames, analysis.key.sample_rate, analysis, neutral);
    PitchNetShapeCurve result{full.hop, std::vector<float>(full.ratios.size()),
        std::vector<float>(full.ratios.size(), std::numeric_limits<float>::quiet_NaN())};
    for (std::size_t i = 0; i < full.ratios.size(); ++i) {
        if (!full.voiced[i]) continue;
        result.semitones[i] = 12.0f * std::log2(full.ratios[i] / flat.ratios[i]);
        result.target_midi[i] = 69.0f + 12.0f * std::log2(full.f0[i] * full.ratios[i] / 440.0f);
    }
    return result;
}


std::string PitchNetProcessor::render_cache_key(const PitchInstance& instance,
                                                std::uint32_t channels) {
    std::ostringstream key;
    key.imbue(std::locale::classic());
    const bool legacy = instance.analysis.recipe == legacy_recipe;
    key << (legacy ? "MR-Pitch-Render-v1|" : "MR-Pitch-Render-v2|")
        << (legacy ? legacy_commit : pitchnet_commit) << '|' << psola_revision << '|'
        << instance.analysis.source_sha256 << '|' << instance.analysis.recipe << '|'
        << instance.analysis.sample_rate << '|' << instance.analysis.source_frames << '|'
        << channels << '|' << instance.bypass;
    for (const auto& edit : instance.edits) {
        key << '|' << edit.begin << ':' << edit.end << ':'
            << std::hex << std::bit_cast<std::uint64_t>(edit.original_pitch) << ':'
            << std::bit_cast<std::uint64_t>(edit.pitch_shift()) << std::dec;
        if(edit.drift_correction!=0.0)
            key << ':' << std::hex << std::bit_cast<std::uint64_t>(edit.drift_correction) << std::dec;
        if(edit.contour!=PitchContour{})
            key << ":contour:" << std::hex << std::bit_cast<std::uint64_t>(edit.contour.modulation) << ':'
                << std::bit_cast<std::uint64_t>(edit.contour.left_slope) << ':'
                << std::bit_cast<std::uint64_t>(edit.contour.right_slope) << std::dec;
        for(const auto& point:edit.drawn_curve)
            key << ":point:" << point.sample << ':' << std::hex << std::bit_cast<std::uint64_t>(point.semitones) << std::dec;
    }
    // Pure segmentation does not enter the key; only actual extra DSP does.
    for(const auto& span:instance.segment_shifts)
        key<<":segment-shift-v1:"<<span.begin<<':'<<span.end<<':'<<std::hex
            <<std::bit_cast<std::uint64_t>(span.semitones)<<std::dec;
    for(const auto& span:instance.segment_overrides){
        key<<":segment-control-v1:"<<static_cast<unsigned>(span.parameter)<<':'<<span.begin<<':'<<span.end
            <<':'<<span.domain_begin<<':'<<span.domain_end<<':'<<std::hex
            <<std::bit_cast<std::uint64_t>(span.value)<<':'<<std::bit_cast<std::uint64_t>(span.reference)<<std::dec;
        for(const auto& point:span.curve)
            key<<":point:"<<point.sample<<':'<<std::hex<<std::bit_cast<std::uint64_t>(point.semitones)<<std::dec;
    }
    for (const auto& anchor : instance.timing)
        key << ":timing-psola-v1:" << anchor.source << ':' << anchor.output;
    for (const auto& edit : instance.tone)
        key << ":tone-v1:" << edit.range.begin << ':' << edit.range.end << ':' << edit.breath
            << ':' << std::hex << std::bit_cast<std::uint32_t>(edit.formant)
            << ':' << std::bit_cast<std::uint32_t>(edit.level_db)
            << ':' << std::bit_cast<std::uint32_t>(edit.balance) << std::dec;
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

    // Keep the 16 ms detector grid: resampling first smears the jump edges.
    repair_detector_frames(f0, mono, static_cast<int>(source->sample_rate), stop);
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
    std::function<void(float)> progress,
    PitchRenderStats* stats, PitchRenderScope scope) {
    if (stats) *stats = {};
    if (scope.session.stop_requested()) throw std::runtime_error("MR Pitch session closed");
    if (!source) throw std::invalid_argument("Missing PitchNet render source");
    validate_source(*source);
    if (!has_effective_edits(instance)) return {};
    if (instance.analysis != analysis.key || !supports_analysis(analysis.key.recipe))
        throw std::invalid_argument("PitchNet render analysis does not match the clip instance");

    const auto fingerprint_source = [&] {
        const auto start = stats ? DiagnosticClock::now() : DiagnosticClock::time_point{};
        auto value = audio::fingerprint_stretch_source(*source, stop);
        if (stats) {
            stats->fingerprint_ms += diagnostic_elapsed_ms(start);
            ++stats->fingerprint_checks;
        }
        return value;
    };
    const auto fingerprint = fingerprint_source();
    validate_key(*source, instance.analysis, fingerprint);
    const auto frames = source->frames();
    const auto bytes = static_cast<std::uintmax_t>(frames) * source->channels * sizeof(float);
    if (bytes > max_cache_bytes)
        throw std::invalid_argument("PitchNet cache exceeds 512 MiB; split the source region first");
    // Saved and unsaved projects use the same virtual PCM path. Project root
    // is retained for API compatibility only; no generated WAV is read/written.
    (void)project_root;
    const auto channels=source->channels;
    auto previous=impl_->previous(instance.analysis,channels,scope);
    const bool previousValid=current_previous(*source,instance,previous);
    auto labels=previous.labels;
    if(progress)progress(0.0f);
    const auto pcmStart=stats?DiagnosticClock::now():DiagnosticClock::time_point{};
    auto regions=render_pitch_regions(*source,instance,analysis,previous,labels,stats,stop,
        [&](float value){if(progress)progress(0.1f+value*0.75f);});
    if (!instance.timing.empty())
        regions=render_timing_regions(*source,analysis,instance,regions,*labels,stop);
    if (!instance.tone.empty())
        regions=tone::render_regions(*source,analysis,instance,regions,*labels,stop);
    if(stats)stats->pcm_build_ms+=diagnostic_elapsed_ms(pcmStart);
    const auto publishStart=stats?DiagnosticClock::now():DiagnosticClock::time_point{};
    auto entry=make_regional_cache(source,std::move(regions),previous,previousValid,fingerprint,stop,stats);
    if(stats)stats->cache_load_ms+=diagnostic_elapsed_ms(publishStart);
    const auto after=fingerprint_source();
    if(after.digest!=fingerprint.digest||after.time!=fingerprint.time||after.bytes!=fingerprint.bytes)
        throw std::runtime_error("PitchNet source changed during regional preparation");
    if(stop.stop_requested())throw std::runtime_error("PitchNet render cancelled");
    if (scope.session.stop_requested()) throw std::runtime_error("MR Pitch session closed");
    impl_->remember(scope,instance,channels,entry,labels);
    if(progress)progress(1.0f);
    return entry;
}

} // namespace mrs::desktop
