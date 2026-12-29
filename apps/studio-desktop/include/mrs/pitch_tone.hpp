#pragma once
#include <mrs/pitch.hpp>
#include <mrs/audio.hpp>
#include <stop_token>

namespace mrs::desktop::tone {
// All intervals are half-open in source samples, even after timing edits.
using Span = PitchToneSpan;
struct Event {
    Span range;
    std::optional<Span> owner; // Outside consonant, otherwise an independent breath.
};
struct Map {
    PitchAnalysisKey key;
    int hop{};
    std::vector<std::uint8_t> labels;
    std::vector<float> target_hz;
    std::vector<Span> notes;
    std::vector<Event> outside;
};
using Edit = PitchToneEdit;
enum class Restore { formant, level, balance, all };
void restore(Edit&, Restore);
Map analyse(const std::vector<float>& mono, const pitch::Analysis&, const PitchInstance&,
            std::stop_token = {});
// Worker-only source-domain classification for the native editor.
std::vector<Span> independent_breaths(const audio::AudioData&, const pitch::Analysis&, const PitchInstance&, std::stop_token = {});
// A prepared channel in output time. Render from the unmodified input on
// every preview, so cancel/reset do not require inverse gain or inverse FFT.
std::vector<float> render(const std::vector<float>& input, const Map&,
                          const std::vector<PitchTimingAnchor>& timing,
                          const std::vector<Edit>&, std::stop_token = {});
} // namespace mrs::desktop::tone
