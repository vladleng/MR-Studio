#pragma once
#include <mrs/core.hpp>
#include <mutex>

namespace mrs::pitch {
// Immutable runtime analysis; never mutated by a clip edit. Caller provides
// content and recipe digests (including model, preprocessing and parameters).
struct AnalysisNote {
    Sample begin{}, end{};
    double midi_pitch{};
    bool operator==(const AnalysisNote&) const = default;
};
struct PitchFrame {
    Sample source_sample{};
    float hz{}, confidence{};
    bool operator==(const PitchFrame&) const = default;
};
struct Analysis {
    PitchAnalysisKey key;
    std::vector<AnalysisNote> notes;
    std::vector<PitchFrame> frames;
    bool operator==(const Analysis&) const = default;
};
// One control-owned cache per project, worker-safe; never called from audio RT.
// No mutable ownership escapes the cache; erasure cannot invalidate a reader.
class AnalysisCache {
public:
    std::shared_ptr<const Analysis> publish(Analysis);
    std::shared_ptr<const Analysis> find(const PitchAnalysisKey&) const;
    void clear();
private:
    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<const Analysis>> entries_;
};
// The projection owns its project snapshot, not another editable copy.
// All analyzed clips are visible; only the active track is editable in stage 2.
struct InstanceView {
    Id clip, track;
    Sample start{}, length{};
    double source_begin{}, source_end{}, time_ratio{1};
    bool editable{};
};
class Session {
public:
    explicit Session(std::shared_ptr<const Project> project);
    std::vector<InstanceView> instances(const Id& active_track) const;
    const Clip* find(const Id&) const noexcept;
private:
    std::shared_ptr<const Project> project_;
};
// Atomically replace one clip's instance via the existing project store.
// Exact baseline prevents a stale worker/gesture overwriting newer edits.
class SetInstance final : public ICommand {
public:
    SetInstance(Clip expected,std::optional<PitchInstance> next):expected_(std::move(expected)),next_(std::move(next)){}
    std::string_view name() const override {return "MR Pitch edit";}
    void apply(Project&) const override;
private:
    Clip expected_;
    std::optional<PitchInstance> next_;
};
} // namespace mrs::pitch
