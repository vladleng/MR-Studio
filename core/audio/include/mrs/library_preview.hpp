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
    std::int64_t sustainCentre{-1}; // Absolute source frame, negative for one-shot playback.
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
    void retune(double semitones) noexcept;
    void release() noexcept {targetSpeed_.store(0.f,std::memory_order_release);}
    void cancel_editor() noexcept;
    void stop() noexcept;
    Status status() const noexcept;
    void mix(float* interleaved,std::uint32_t frames,std::uint32_t channels,bool allowed,
             std::span<const std::size_t> outputs={},const float* envelope=nullptr,float level=1.f) noexcept;
private:
    struct Frame {
        std::uint64_t generation{};
        float left{},right{};
        // Only the first frame of an atomically published held note has a header.
        std::uint16_t loopStart{},count{},ramp{};
    };
    static constexpr std::size_t ringSize=1u<<15;
    void worker(std::stop_token);
    struct Request;
    void prepare_hold(const Request&,const AudioData&,std::stop_token);
    // Single audio consumer, reset on each new generation.
    struct Cursor {
        std::uint64_t generation{};
        double position{},speed{1.},join{};
        float gain{1.f};
        std::uint32_t crossfadeLeft{};
    } cursor_;
    static_assert(std::atomic<float>::is_always_lock_free);
    std::atomic<float> targetSpeed_{1.f};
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
    std::atomic<std::uint64_t> editor_{0};
    std::stop_source cancellation_;
    std::mutex mutex_;
    std::condition_variable_any wake_;
    Request request_;
    std::jthread thread_;
};
} // namespace mrs::audio
