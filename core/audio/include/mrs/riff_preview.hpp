#pragma once
#include <mrs/midi_playback.hpp>
#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

namespace mrs::audio {
// Single control producer / device consumer, analogous to prepared velocity
// publication. All scheduler tables and owners are allocated/reclaimed outside
// the callback. A new request supersedes a pending one, never an active owner.
class RiffPreview {
    struct Plan {MidiPlayback playback;std::size_t track{};Sample length{},position{};std::uint64_t generation{};std::atomic<bool> retired{};};
public:
    bool start(std::size_t track,std::vector<PlaybackMidiNote> notes,Sample length,std::uint64_t generation,std::vector<PlaybackMidiEvent> controls={}){
        if((notes.empty()&&controls.empty())||length<=0||length>max_sample)return false;
        std::erase_if(owners_,[](const auto& owner){return owner->retired.load(std::memory_order_acquire);});
        if(owners_.size()>=4)return false;
        auto plan=std::make_unique<Plan>();plan->track=track;plan->length=length;plan->generation=generation;plan->playback.prepare(std::move(notes),std::move(controls));auto* next=plan.get();owners_.push_back(std::move(plan));retire(pending_.exchange(next,std::memory_order_acq_rel));return true;
    }
    void stop() noexcept{retire(pending_.exchange(&stopToken_,std::memory_order_acq_rel));}
    bool playing() const noexcept{const auto* next=pending_.load(std::memory_order_acquire);return next?next!=&stopToken_:activeFlag_.load(std::memory_order_acquire);}
    // Called only when the device is quiescent (prepare/reset).
    void reset() noexcept{pending_.store(nullptr,std::memory_order_relaxed);active_=nullptr;activeFlag_.store(false,std::memory_order_relaxed);owners_.clear();}
    // The existing engine panic/graph replacement owns physical note cleanup.
    void discard() noexcept{retire(pending_.exchange(nullptr,std::memory_order_acq_rel));finish();}
    void invalidateTrack(std::size_t track) noexcept{retire(pending_.exchange(nullptr,std::memory_order_acq_rel));if(active_&&active_->track==track)finish();}
    template<class Allow> bool render(std::vector<processing::MidiBuffer>& buffers,std::uint32_t frames,std::uint64_t generation,bool transportBusy,Allow allow) noexcept{
        if(!active_&&!pending_.load(std::memory_order_acquire))return true;
        auto* next=pending_.exchange(nullptr,std::memory_order_acquire);bool ok=true;
        if(active_&&(next||transportBusy||active_->generation!=generation||active_->position>=active_->length||!allow(active_->track))){
            // Old graph already panicked on generation change. Never inject old
            // track's Note Off into the new graph.
            if(active_->generation==generation&&active_->track<buffers.size())
                ok=active_->playback.render(active_->position,frames,false,buffers[active_->track],true);
            finish();
        }
        if(next&&next!=&stopToken_){if(ok&&!transportBusy&&next->generation==generation&&next->track<buffers.size()&&allow(next->track)){active_=next;activeFlag_.store(true,std::memory_order_release);}else retire(next);}
        if(active_){ok=active_->playback.render(active_->position,frames,true,buffers[active_->track])&&ok;active_->position=(std::min)(max_sample,active_->position+frames);if(!ok)finish();}
        return ok;
    }
private:
    void retire(Plan* plan) noexcept{if(plan&&plan!=&stopToken_)plan->retired.store(true,std::memory_order_release);}
    void finish() noexcept{auto* old=active_;active_=nullptr;activeFlag_.store(false,std::memory_order_release);retire(old);}
    std::vector<std::unique_ptr<Plan>> owners_;Plan stopToken_;std::atomic<Plan*> pending_{};Plan* active_{};std::atomic<bool> activeFlag_{};
};
} // namespace mrs::audio
