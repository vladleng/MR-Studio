#pragma once
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <thread>

namespace mrs::audio {
struct AudioData;
// Half-open source frames at the device rate. Preparation runs on the
// existing preview worker and may retain immutable regional PCM overlays.
struct PreviewRange {
    std::int64_t first{},end{};
    std::function<std::shared_ptr<const AudioData>(std::stop_token)> prepare;
    double semitones{}; // Relative to the prepared PCM, editor preview only.
    // Optional sequential stereo source, pulled only by the preview worker.
    std::function<void(std::span<float>,std::stop_token)> camera_audio{};
    bool camera_solo{};
};

// Optional, user-triggered sample audition through the existing audio callback.
// Never owns or opens an audio device and never changes the project's transport.
class LibraryPreviewStream final {
public:
    struct Status { bool playing{}; float progress{}; bool failed{}; };
    LibraryPreviewStream();
    ~LibraryPreviewStream();
    LibraryPreviewStream(const LibraryPreviewStream&)=delete;
    LibraryPreviewStream& operator=(const LibraryPreviewStream&)=delete;
    void play(std::filesystem::path path,std::uint32_t output_rate,double fraction=0);
    std::uint64_t play(PreviewRange,std::uint32_t output_rate);
    bool active(std::uint64_t gen) const noexcept {return gen&&active_.load(std::memory_order_acquire)==gen;}
    void release(std::uint64_t gen) noexcept {releaseGeneration_.store(gen,std::memory_order_release);}
    void cancel_editor() noexcept;
    void stop() noexcept;
    Status status() const noexcept;
    void mix(float* interleaved,std::uint32_t frames,std::uint32_t channels,bool allowed,
             std::span<const std::size_t> outputs={},const float* envelope=nullptr,float level=1.f) noexcept;
private:
    struct Frame {
        std::uint64_t generation{};
        float left{},right{};
    };
    static constexpr std::size_t ringSize=1u<<15;
    void worker(std::stop_token);
    std::atomic<std::uint64_t> releaseGeneration_{0};
    std::atomic<std::uint32_t> fadeFrames_{1};
    // Only the audio consumer advances the release.
    std::uint64_t fading_{};
    std::uint32_t remaining_{},duration_{};
    std::array<Frame,ringSize> ring_{};
    std::atomic<std::uint64_t> read_{0},write_{0},generation_{0},finished_{0};
    std::atomic<std::uint64_t> position_{0},length_{0};
    std::atomic<std::uint64_t> active_{0};
    std::atomic<std::uint64_t> failed_{0};
    struct Request {
        std::uint64_t generation{};
        std::filesystem::path path;
        std::uint32_t output_rate{};
        double fraction{};
        PreviewRange range{};
        std::stop_token stop{};
    };
    std::uint64_t submit(Request);
    std::atomic<std::uint64_t> solo_generation_{0};
    std::atomic<std::uint64_t> editor_{0};
    std::stop_source cancellation_;
    std::mutex mutex_;
    std::condition_variable_any wake_;
    Request request_;
    std::jthread thread_;
};
} // namespace mrs::audio
