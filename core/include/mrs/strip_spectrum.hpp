#pragma once
#include <mrs/core.hpp>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <memory>
#include <numbers>
#include <span>

namespace mrs::processing {
// A display-only, bounded single-producer/single-consumer tap. The producer
// never allocates, waits, or computes FFTs. Slot ownership transfers by CAS.
inline constexpr std::size_t strip_fft_size=4096;
struct StripSpectrumFrame {
    std::array<float,strip_fft_size> preLeft{},preRight{},postLeft{},postRight{};
    std::uint64_t serial{};
};
class StripSpectrumTap {
    struct Slot {std::atomic<unsigned> state{};StripSpectrumFrame frame;}; // free, writing, ready, reading
    std::array<Slot,3> slots_{};
    std::atomic<bool> enabled_{};
    std::atomic<unsigned> epoch_{};
    unsigned producerEpoch_{};
    int slot_{-1};
    std::size_t offset_{},pending_{};
    std::uint64_t serial_{};
    const std::uint32_t rate_;
    void abandon() noexcept {
        if(slot_>=0)slots_[static_cast<std::size_t>(slot_)].state.store(0,std::memory_order_release);
        slot_=-1;offset_=pending_=0;
    }
    static void copy(std::span<const float> audio,std::uint32_t channels,std::size_t count,float* left,float* right) noexcept {
        if(!channels)return;
        for(std::size_t i=0;i<count;++i){
            const auto l=audio[i*channels],r=audio[i*channels+(channels>1?1u:0u)];
            left[i]=std::isfinite(l)?l:0.f;right[i]=std::isfinite(r)?r:0.f;
        }
    }
public:
    explicit StripSpectrumTap(std::uint32_t rate):rate_(rate){}
    std::uint32_t sample_rate() const noexcept {return rate_;}
    void set_enabled(bool value) noexcept {
        if(enabled_.exchange(value,std::memory_order_acq_rel)!=value)epoch_.fetch_add(1,std::memory_order_release);
    }
    bool enabled() const noexcept {return enabled_.load(std::memory_order_relaxed);}
    void begin(std::span<const float> audio,std::uint32_t frames,std::uint32_t channels) noexcept {
        const auto epoch=epoch_.load(std::memory_order_acquire);
        if(epoch!=producerEpoch_){abandon();producerEpoch_=epoch;}
        if(!enabled_.load(std::memory_order_acquire)){abandon();return;}
        if(!channels||audio.size()<std::size_t(frames)*channels)return;
        if(slot_<0){
            for(std::size_t i=0;i<slots_.size();++i){unsigned free=0;
                if(slots_[i].state.compare_exchange_strong(free,1,std::memory_order_acquire,std::memory_order_relaxed)){slot_=static_cast<int>(i);break;}
            }
        }
        if(slot_<0)return; // slow consumer: drop rather than block
        pending_=(std::min)(std::size_t(frames),strip_fft_size-offset_);
        auto& f=slots_[static_cast<std::size_t>(slot_)].frame;
        copy(audio,channels,pending_,f.preLeft.data()+offset_,f.preRight.data()+offset_);
    }
    void end(std::span<const float> audio,std::uint32_t channels) noexcept {
        if(slot_<0||!pending_)return;
        if(!channels||audio.size()<pending_*channels){abandon();return;}
        auto& s=slots_[static_cast<std::size_t>(slot_)];auto& f=s.frame;
        copy(audio,channels,pending_,f.postLeft.data()+offset_,f.postRight.data()+offset_);
        offset_+=pending_;pending_=0;
        if(offset_==strip_fft_size){f.serial=++serial_;s.state.store(2,std::memory_order_release);slot_=-1;offset_=0;}
    }
    bool latest(StripSpectrumFrame& out) noexcept {
        bool have=false;
        for(auto& s:slots_){unsigned ready=2;
            if(!s.state.compare_exchange_strong(ready,3,std::memory_order_acquire,std::memory_order_relaxed))continue;
            if(!have||s.frame.serial>out.serial){out=s.frame;have=true;}
            s.state.store(0,std::memory_order_release);
        }
        return have;
    }
};
static_assert(std::atomic<unsigned>::is_always_lock_free&&std::atomic<bool>::is_always_lock_free);
// Lookup is control-thread only. The graph owns the tap; registry holds weak refs.
std::shared_ptr<StripSpectrumTap> find_strip_spectrum(std::uint64_t graph,const Id& slot);
struct StripSpectrumBins {
    std::array<float,strip_fft_size/2+1> pre{},post{};
};
// Non-realtime: Hann-window FFT, average stereo energy (no phase cancellation).
inline StripSpectrumBins analyse_strip_spectrum(const StripSpectrumFrame& frame) {
    using C=std::complex<double>;
    std::array<C,strip_fft_size> work{};
    std::array<double,strip_fft_size/2+1> power{};
    StripSpectrumBins bins;
    const auto channel=[&](const std::array<float,strip_fft_size>& samples){
        constexpr auto n=strip_fft_size;
        for(std::size_t i=0;i<n;++i)work[i]=double(samples[i])*(.5-.5*std::cos(2*std::numbers::pi*double(i)/double(n-1)));
        for(std::size_t i=1,j=0;i<n;++i){std::size_t bit=n>>1;for(;j&bit;bit>>=1)j^=bit;j^=bit;if(i<j)std::swap(work[i],work[j]);}
        for(std::size_t len=2;len<=n;len*=2){const auto step=std::polar(1.,-2*std::numbers::pi/double(len));
            for(std::size_t i=0;i<n;i+=len){C w{1,0};for(std::size_t j=0;j<len/2;++j){const auto a=work[i+j],b=work[i+j+len/2]*w;work[i+j]=a+b;work[i+j+len/2]=a-b;w*=step;}}}
        // Hann coherent gain; a full-scale sinusoid reads approximately 0 dBFS.
        const auto scale=4./double(n-1);
        for(std::size_t i=0;i<power.size();++i)power[i]+=.5*std::norm(work[i])*scale*scale;
    };
    const auto pair=[&](const auto& l,const auto& r,auto& out){power.fill(0);channel(l);channel(r);for(std::size_t i=0;i<power.size();++i)out[i]=float(10*std::log10((std::max)(1e-12,power[i])));};
    pair(frame.preLeft,frame.preRight,bins.pre);pair(frame.postLeft,frame.postRight,bins.post);return bins;
}
}
