#include <mrs/pitch_net.hpp>
#include <mrs/sha256.hpp>
#include <mrs/stretch_cache.hpp>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
std::vector<float> make_synthetic_voice(int sample_rate, int frames) {
    std::vector<float> audio(static_cast<std::size_t>(frames), 0.0f);
    constexpr double pi = 3.14159265358979323846;
    constexpr double fundamental = 220.0;
    for (int i = 0; i < frames; ++i) {
        const double time = static_cast<double>(i) / sample_rate;
        double sample{};
        for (int harmonic = 1; harmonic <= 8; ++harmonic) {
            const double amplitude = 1.0 / static_cast<double>(harmonic * harmonic);
            sample += amplitude * std::sin(2.0 * pi * fundamental * harmonic * time + 0.035 * harmonic);
        }
        const double envelope = 0.72 + 0.18 * std::sin(2.0 * pi * 1.1 * time);
        audio[static_cast<std::size_t>(i)] = static_cast<float>(0.35 * envelope * sample);
    }
    return audio;
}

float median_f0(const mrs::pitch::Analysis& analysis, mrs::Sample begin, mrs::Sample end) {
    std::vector<float> voiced;
    for (const auto& frame : analysis.frames)
        if (frame.source_sample >= begin && frame.source_sample < end &&
            frame.hz > 0.0f && frame.confidence >= 0.5f)
            voiced.push_back(frame.hz);
    if (voiced.size() < 20) return 0.0f;
    const auto middle = voiced.begin() + static_cast<std::ptrdiff_t>(voiced.size() / 2);
    std::nth_element(voiced.begin(), middle, voiced.end());
    return *middle;
}

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI juce_initialiser;
    try {
        if (argc != 2) throw std::runtime_error("Expected PitchNet model directory argument");
        const auto models = std::filesystem::path(argv[1]);
        auto source = std::make_shared<mrs::audio::AudioData>();
        source->sample_rate = 44100;
        source->channels = 1;
        source->samples = make_synthetic_voice(44100, 44100 * 2);
        source->validate();

        const auto fingerprint = mrs::audio::fingerprint_stretch_source(*source);
        mrs::PitchAnalysisKey key;
        key.source_sha256 = fingerprint.digest;
        key.recipe = mrs::desktop::PitchNetProcessor::analysis_recipe();
        key.sample_rate = source->sample_rate;
        key.source_frames = source->frames();

        mrs::desktop::PitchNetProcessor processor(models);
        const auto analysis = processor.analyze(source, key);
        require(analysis.key == key, "PitchNet analysis key mismatch");
        require(analysis.frames.size() > 20, "SwiftF0 produced too few frames");
        const auto source_median = median_f0(analysis, 0, source->frames());
        require(source_median >= 150.0f && source_median <= 300.0f,
                "SwiftF0 median is outside the 220 Hz synthetic source range");

        mrs::PitchInstance instance;
        instance.analysis = key;
        instance.edits.push_back({44100 / 5, 44100 * 9 / 5, 57.0, 12.0});
        const auto render_key = mrs::desktop::PitchNetProcessor::render_cache_key(instance, 1);
        auto changed = instance;
        changed.edits.front().semitones = 7.0;
        require(render_key != mrs::desktop::PitchNetProcessor::render_cache_key(changed, 1),
                "PitchNet render cache key ignored note edits");

        auto rendered = processor.prepare_cache(source, instance, analysis);
        require(static_cast<bool>(rendered), "PitchNet did not prepare edited PCM");
        require(rendered->data->sample_rate == source->sample_rate &&
                rendered->data->channels == source->channels &&
                rendered->data->frames() == source->frames(),
                "PitchNet changed source PCM geometry");

        const auto rendered_fingerprint = mrs::audio::fingerprint_stretch_source(*rendered->data);
        mrs::PitchAnalysisKey rendered_key;
        rendered_key.source_sha256 = rendered_fingerprint.digest;
        rendered_key.recipe = key.recipe;
        rendered_key.sample_rate = rendered->data->sample_rate;
        rendered_key.source_frames = rendered->data->frames();
        const auto rendered_analysis = processor.analyze(rendered->data, rendered_key);
        const auto shifted_median = median_f0(rendered_analysis, 44100 / 3, 44100 * 5 / 3);
        require(shifted_median >= source_median * 1.5f &&
                shifted_median <= source_median * 2.5f,
                "PitchNet PSOLA render did not produce the expected octave shift");

        auto bypass = instance;
        bypass.bypass = true;
        require(!processor.prepare_cache(source, bypass, analysis),
                "PitchNet bypass unexpectedly rendered PCM");

        std::cout << "PitchNet integration PASS: source=" << source_median
                  << " Hz, shifted=" << shifted_median << " Hz, notes="
                  << analysis.notes.size() << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "PitchNet integration FAIL: " << e.what() << "\n";
        return 1;
    }
}
