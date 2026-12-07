// SPDX-License-Identifier: AGPL-3.0-only
// Development-only harness linked against SessionLoops/PitchNet (pinned upstream revision).
#include "Audio/GAMEDetector.h"
#include "Audio/SwiftF0PitchDetector.h"
#include "Audio/Synthesis/PsolaSynthesizer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
constexpr int kPitchHopSize = 512;
constexpr float kVoicedThreshold = SwiftF0PitchDetector::DEFAULT_THRESHOLD;

struct F0Summary
{
    float medianHz = 0.0f;
    float voicedRatio = 0.0f;
    std::size_t voicedFrames = 0;
};

float interpolate(const std::vector<float>& values, double position)
{
    if (values.empty())
        return 0.0f;

    const double last = static_cast<double>(values.size() - 1);
    const double bounded = std::clamp(position, 0.0, last);
    const auto left = static_cast<std::size_t>(std::floor(bounded));
    const auto right = std::min(left + 1, values.size() - 1);
    const float amount = static_cast<float>(bounded - static_cast<double>(left));
    return values[left] * (1.0f - amount) + values[right] * amount;
}

float median(std::vector<float> values)
{
    if (values.empty())
        return 0.0f;

    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    const float upper = *middle;
    if ((values.size() & 1u) != 0u)
        return upper;

    const auto lower = std::max_element(values.begin(), middle);
    return (*lower + upper) * 0.5f;
}

F0Summary summarizeF0(const std::vector<float>& f0,
                      const std::vector<float>& confidence)
{
    F0Summary summary;
    const auto count = std::min(f0.size(), confidence.size());
    std::vector<float> voiced;
    voiced.reserve(count);

    for (std::size_t i = 0; i < count; ++i)
        if (f0[i] > 0.0f && confidence[i] >= kVoicedThreshold)
            voiced.push_back(f0[i]);

    summary.voicedFrames = voiced.size();
    summary.voicedRatio = count == 0
        ? 0.0f
        : static_cast<float>(voiced.size()) / static_cast<float>(count);
    summary.medianHz = median(std::move(voiced));
    return summary;
}

bool loadMonoAudio(const juce::File& file,
                   std::vector<float>& mono,
                   int& sampleRate,
                   std::string& error)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (!reader)
    {
        error = "Could not open input audio: " + file.getFullPathName().toStdString();
        return false;
    }

    if (reader->lengthInSamples <= 0 ||
        reader->lengthInSamples > std::numeric_limits<int>::max() ||
        reader->numChannels == 0)
    {
        error = "Input WAV has an unsupported duration or channel count";
        return false;
    }

    const int numSamples = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> decoded(static_cast<int>(reader->numChannels), numSamples);
    if (!reader->read(&decoded, 0, numSamples, 0, true, true))
    {
        error = "Could not decode input audio";
        return false;
    }

    mono.assign(static_cast<std::size_t>(numSamples), 0.0f);
    const float channelScale = 1.0f / static_cast<float>(decoded.getNumChannels());
    for (int channel = 0; channel < decoded.getNumChannels(); ++channel)
    {
        const float* samples = decoded.getReadPointer(channel);
        for (int i = 0; i < numSamples; ++i)
            mono[static_cast<std::size_t>(i)] += samples[i] * channelScale;
    }

    sampleRate = static_cast<int>(std::lround(reader->sampleRate));
    if (sampleRate <= 0)
    {
        error = "Input audio has an invalid sample rate";
        return false;
    }

    return true;
}

bool writeMonoWav(const juce::File& file,
                  const std::vector<float>& audio,
                  int sampleRate,
                  std::string& error)
{
    if (audio.empty() ||
        audio.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
    {
        error = "Rendered audio has an unsupported length";
        return false;
    }

    file.getParentDirectory().createDirectory();
    juce::WavAudioFormat wav;
    auto stream = std::make_unique<juce::FileOutputStream>(file);
    if (!stream->openedOk())
    {
        error = "Could not create output file: " + file.getFullPathName().toStdString();
        return false;
    }

    std::unique_ptr<juce::OutputStream> output = std::move(stream);
    const auto options = juce::AudioFormatWriterOptions{}
        .withSampleRate(static_cast<double>(sampleRate))
        .withChannelLayout(juce::AudioChannelSet::mono())
        .withBitsPerSample(24);
    auto writer = wav.createWriterFor(output, options);
    if (!writer)
    {
        error = "Could not create 24-bit WAV writer";
        return false;
    }

    const int numSamples = static_cast<int>(audio.size());
    juce::AudioBuffer<float> buffer(1, numSamples);
    buffer.copyFrom(0, 0, audio.data(), numSamples);
    if (!writer->writeFromAudioSampleBuffer(buffer, 0, numSamples))
    {
        error = "Could not write rendered WAV";
        return false;
    }

    writer.reset();
    return true;
}

bool loadModels(const juce::File& modelsDirectory,
                SwiftF0PitchDetector& pitchDetector,
                GAMEDetector& gameDetector,
                std::string& error)
{
    if (!pitchDetector.loadModel(modelsDirectory.getChildFile("swift_f0.onnx")))
    {
        error = "SwiftF0 model load failed: " +
                pitchDetector.getLastError().toStdString();
        return false;
    }

    if (!gameDetector.loadModels(modelsDirectory.getChildFile("GAME"), GPUProvider::CPU))
    {
        error = "GAME model load failed: " +
                gameDetector.getLastError().toStdString();
        return false;
    }

    return true;
}

bool buildPsolaRequest(const std::vector<float>& source,
                       int sampleRate,
                       const std::vector<float>& f0,
                       const std::vector<float>& confidence,
                       float semitones,
                       DspSynthesisRequest& request,
                       std::string& error)
{
    if (source.empty() || sampleRate <= 0 || f0.empty() || confidence.empty())
    {
        error = "Pitch analysis did not produce usable F0 data";
        return false;
    }

    const int numFrames = static_cast<int>(
        (source.size() + static_cast<std::size_t>(kPitchHopSize - 1)) /
        static_cast<std::size_t>(kPitchHopSize));

    request.source = source;
    request.sourceStartSample = 0;
    request.hopSize = kPitchHopSize;
    request.numOutputFrames = numFrames;
    request.sampleRate = sampleRate;
    request.preserveFormants = true;
    request.sourceFrame.resize(static_cast<std::size_t>(numFrames));
    request.pitchRatio.assign(
        static_cast<std::size_t>(numFrames),
        std::pow(2.0f, semitones / 12.0f));
    request.sourceF0.assign(static_cast<std::size_t>(numFrames), 0.0f);
    request.sourceVoiced.assign(static_cast<std::size_t>(numFrames), 0u);

    for (int frame = 0; frame < numFrames; ++frame)
    {
        request.sourceFrame[static_cast<std::size_t>(frame)] =
            static_cast<double>(frame);

        const double seconds =
            static_cast<double>(frame * kPitchHopSize) /
            static_cast<double>(sampleRate);
        const double f0Frame = seconds / SwiftF0PitchDetector::FRAME_TIME;
        const float hz = interpolate(f0, f0Frame);
        const float frameConfidence = interpolate(confidence, f0Frame);

        if (hz > 0.0f && frameConfidence >= kVoicedThreshold)
        {
            request.sourceF0[static_cast<std::size_t>(frame)] = hz;
            request.sourceVoiced[static_cast<std::size_t>(frame)] = 1u;
        }
    }

    // PSOLA needs a dense F0 curve across unvoiced gaps. The voiced mask stays
    // authoritative, so interpolated values are not treated as voiced.
    std::vector<int> previousVoiced(static_cast<std::size_t>(numFrames), -1);
    int previous = -1;
    int voicedCount = 0;
    for (int frame = 0; frame < numFrames; ++frame)
    {
        if (request.sourceVoiced[static_cast<std::size_t>(frame)] != 0u)
        {
            previous = frame;
            ++voicedCount;
        }
        previousVoiced[static_cast<std::size_t>(frame)] = previous;
    }

    if (voicedCount == 0)
    {
        error = "SwiftF0 found no voiced frames above its confidence threshold";
        return false;
    }

    int next = -1;
    for (int frame = numFrames - 1; frame >= 0; --frame)
    {
        const auto index = static_cast<std::size_t>(frame);
        if (request.sourceVoiced[index] != 0u)
        {
            next = frame;
            continue;
        }

        const int before = previousVoiced[index];
        if (before < 0)
            request.sourceF0[index] = request.sourceF0[static_cast<std::size_t>(next)];
        else if (next < 0)
            request.sourceF0[index] = request.sourceF0[static_cast<std::size_t>(before)];
        else
        {
            const int beforeDistance = frame - before;
            const int afterDistance = next - frame;
            const int nearest = beforeDistance <= afterDistance ? before : next;
            request.sourceF0[index] = request.sourceF0[static_cast<std::size_t>(nearest)];
        }
    }

    return true;
}

bool renderPsola(const std::vector<float>& source,
                 int sampleRate,
                 const std::vector<float>& f0,
                 const std::vector<float>& confidence,
                 float semitones,
                 std::vector<float>& rendered,
                 std::string& error)
{
    DspSynthesisRequest request;
    if (!buildPsolaRequest(source, sampleRate, f0, confidence,
                           semitones, request, error))
        return false;

    rendered = PsolaSynthesizer::render(request);
    if (rendered.size() < source.size())
    {
        error = "PSOLA returned an incomplete render";
        return false;
    }

    rendered.resize(source.size());
    return true;
}

std::vector<float> makeSyntheticVoice(int sampleRate, int numSamples)
{
    std::vector<float> audio(static_cast<std::size_t>(numSamples), 0.0f);
    constexpr double pi = 3.14159265358979323846;
    constexpr double fundamental = 220.0;

    for (int i = 0; i < numSamples; ++i)
    {
        const double time = static_cast<double>(i) / sampleRate;
        double sample = 0.0;
        for (int harmonic = 1; harmonic <= 8; ++harmonic)
        {
            const double amplitude = 1.0 / static_cast<double>(harmonic * harmonic);
            sample += amplitude * std::sin(
                2.0 * pi * fundamental * harmonic * time + 0.035 * harmonic);
        }

        const double envelope = 0.72 + 0.18 * std::sin(2.0 * pi * 1.1 * time);
        audio[static_cast<std::size_t>(i)] =
            static_cast<float>(0.35 * envelope * sample);
    }

    return audio;
}

void printNoteEvents(const std::vector<GAMEDetector::NoteEvent>& notes)
{
    std::cout << "GAME note events: " << notes.size() << "\n";
    const auto count = std::min<std::size_t>(notes.size(), 12);
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& note = notes[i];
        const double startSeconds =
            static_cast<double>(note.startFrame * GAMEDetector::HOP_SIZE) /
            GAMEDetector::SAMPLE_RATE;
        const double endSeconds =
            static_cast<double>(note.endFrame * GAMEDetector::HOP_SIZE) /
            GAMEDetector::SAMPLE_RATE;
        std::cout << "  " << (note.isRest ? "rest" : "note")
                  << "  " << startSeconds << "s - " << endSeconds
                  << "s  MIDI " << note.midiNote << "\n";
    }
}

int runSelfTest(const juce::File& modelsDirectory)
{
    SwiftF0PitchDetector pitchDetector;
    GAMEDetector gameDetector;
    std::string error;
    if (!loadModels(modelsDirectory, pitchDetector, gameDetector, error))
    {
        std::cerr << error << "\n";
        return 1;
    }

    constexpr int sampleRate = 44100;
    const auto source = makeSyntheticVoice(sampleRate, sampleRate * 2);
    const auto f0 = pitchDetector.extractF0(
        source.data(), static_cast<int>(source.size()), sampleRate);
    const auto confidence = pitchDetector.getLastConfidence();
    const auto sourceSummary = summarizeF0(f0, confidence);

    if (sourceSummary.voicedFrames < 20 ||
        sourceSummary.medianHz < 150.0f ||
        sourceSummary.medianHz > 300.0f)
    {
        std::cerr << "SwiftF0 self-test failed: median F0="
                  << sourceSummary.medianHz << " Hz, voiced ratio="
                  << sourceSummary.voicedRatio << "\n";
        return 1;
    }

    const auto notes = gameDetector.detectNotes(
        source.data(), static_cast<int>(source.size()), sampleRate);
    if (gameDetector.getLastError().isNotEmpty())
    {
        std::cerr << "GAME self-test failed: "
                  << gameDetector.getLastError().toStdString() << "\n";
        return 1;
    }

    std::vector<float> identity;
    if (!renderPsola(source, sampleRate, f0, confidence, 0.0f, identity, error))
    {
        std::cerr << "PSOLA identity render failed: " << error << "\n";
        return 1;
    }

    double squaredError = 0.0;
    for (std::size_t i = 0; i < source.size(); ++i)
    {
        const double delta = static_cast<double>(identity[i]) - source[i];
        squaredError += delta * delta;
    }
    const double identityRmsError =
        std::sqrt(squaredError / static_cast<double>(source.size()));

    std::vector<float> shifted;
    if (!renderPsola(source, sampleRate, f0, confidence, 12.0f, shifted, error))
    {
        std::cerr << "PSOLA pitch-shift render failed: " << error << "\n";
        return 1;
    }

    const auto shiftedF0 = pitchDetector.extractF0(
        shifted.data(), static_cast<int>(shifted.size()), sampleRate);
    const auto shiftedConfidence = pitchDetector.getLastConfidence();
    const auto shiftedSummary = summarizeF0(shiftedF0, shiftedConfidence);
    const float expectedHz = sourceSummary.medianHz * 2.0f;

    std::cout << "SwiftF0 source median: " << sourceSummary.medianHz
              << " Hz; voiced ratio: " << sourceSummary.voicedRatio << "\n";
    std::cout << "SwiftF0 shifted median: " << shiftedSummary.medianHz
              << " Hz; expected near " << expectedHz << " Hz\n";
    std::cout << "PSOLA identity RMS error: " << identityRmsError << "\n";
    printNoteEvents(notes);

    if (identityRmsError > 0.05 ||
        shiftedSummary.voicedFrames < 20 ||
        shiftedSummary.medianHz < expectedHz * 0.75f ||
        shiftedSummary.medianHz > expectedHz * 1.25f)
    {
        std::cerr << "MR Pitch prototype self-test failed\n";
        return 1;
    }

    std::cout << "MR Pitch prototype self-test passed\n";
    return 0;
}

int runFileProbe(const juce::File& inputFile,
                 const juce::File& outputFile,
                 const juce::File& modelsDirectory,
                 float semitones)
{
    std::vector<float> source;
    int sampleRate = 0;
    std::string error;
    if (!loadMonoAudio(inputFile, source, sampleRate, error))
    {
        std::cerr << error << "\n";
        return 1;
    }

    SwiftF0PitchDetector pitchDetector;
    GAMEDetector gameDetector;
    if (!loadModels(modelsDirectory, pitchDetector, gameDetector, error))
    {
        std::cerr << error << "\n";
        return 1;
    }

    const auto f0 = pitchDetector.extractF0(
        source.data(), static_cast<int>(source.size()), sampleRate);
    const auto confidence = pitchDetector.getLastConfidence();
    const auto summary = summarizeF0(f0, confidence);

    const auto notes = gameDetector.detectNotes(
        source.data(), static_cast<int>(source.size()), sampleRate);
    if (gameDetector.getLastError().isNotEmpty())
    {
        std::cerr << "GAME analysis failed: "
                  << gameDetector.getLastError().toStdString() << "\n";
        return 1;
    }

    std::cout << "Input: " << inputFile.getFullPathName() << "\n";
    std::cout << "Sample rate: " << sampleRate << " Hz; duration: "
              << static_cast<double>(source.size()) / sampleRate << " s\n";
    std::cout << "SwiftF0 median: " << summary.medianHz
              << " Hz; voiced ratio: " << summary.voicedRatio << "\n";
    printNoteEvents(notes);

    std::vector<float> rendered;
    if (!renderPsola(source, sampleRate, f0, confidence,
                     semitones, rendered, error))
    {
        std::cerr << "PSOLA render failed: " << error << "\n";
        return 1;
    }

    if (!writeMonoWav(outputFile, rendered, sampleRate, error))
    {
        std::cerr << error << "\n";
        return 1;
    }

    std::cout << "Rendered " << semitones << " semitones with PSOLA to "
              << outputFile.getFullPathName() << "\n";
    return 0;
}

void printUsage()
{
    std::cout
        << "MR Pitch / PitchNet CPU prototype\n"
        << "  mr_pitch_probe --self-test <models-directory>\n"
        << "  mr_pitch_probe <input.wav> <output.wav> <models-directory> [semitones]\n";
}
} // namespace

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;

    try
    {
        if (argc == 3 && std::string(argv[1]) == "--self-test")
            return runSelfTest(juce::File(argv[2]));

        if (argc == 4 || argc == 5)
        {
            const float semitones = argc == 5 ? std::stof(argv[4]) : 1.0f;
            return runFileProbe(
                juce::File(argv[1]),
                juce::File(argv[2]),
                juce::File(argv[3]),
                semitones);
        }

        printUsage();
        return 2;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "MR Pitch prototype exception: "
                  << exception.what() << "\n";
        return 1;
    }
}
