#pragma once
#include <mrs/midi_playback.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

namespace mrs::audio {
struct RiffPreviewOptions {
    bool loop{},sync{};
    // When joining running playback, wait for the next bar. A joint start
    // from stopped transport disables this flag and uses the actual head.
    bool next_bar{true};
    bool riff_adapt{},replace{};
    // Fixed musical anchor for prepared harmonic variants.
    std::optional<double> sync_origin_quarter{};
};
struct RiffPreviewVariation {std::int64_t first_cycle{};std::vector<PlaybackMidiNote> notes;};
// Shared control-thread anchor for preview projection and RT launch.
Tick riff_preview_sync_anchor(const Timeline&,Tick head,bool next_bar,bool replace,bool playing);
// Non-RT: choose one schedule per distinct range of musical cycles.
std::vector<RiffPreviewVariation> prepare_harmonic_riff_preview(const Project&,Project,const Id&,Tick anchor,double advance,
    const std::vector<PlaybackMidiNote>& original,std::size_t controller_count);
struct RiffPreviewState {bool playing{},waiting{};double progress{};};
struct RiffPreviewClock {
    bool playing{},busy{};
    Sample position{};
    double quarter{},quarters_per_frame{};
    processing::MeterContext meter;
    std::optional<LoopRange> loop;
};
// Single control producer / device consumer, analogous to prepared velocity
// publication. All scheduler tables and owners are allocated/reclaimed outside
// the callback. A new request supersedes a pending one, never an active owner.
class RiffPreview {
    struct Plan {
        MidiPlayback playback;
        struct Variation {std::int64_t first_cycle{};std::unique_ptr<MidiPlayback> playback;};
        std::vector<Variation> variants;
        MidiPlayback* current{&playback};
        void select_cycle() noexcept {
            const auto next=std::upper_bound(variants.begin(),variants.end(),cycle,[](auto c,const Variation& v){return c<v.first_cycle;});
            current=next==variants.begin()?&playback:std::prev(next)->playback.get();
        }
        std::size_t track{};
        Sample length{},position{},expected_transport{-1};
        std::uint64_t generation{},request_serial{};
        std::int64_t cycle{};
        RiffPreviewOptions options;
        double origin_quarter{},start_quarter{};
        bool scheduled{},started{},stateful{},rendered{};
        std::atomic<bool> retired{};
    };
public:
    // 48kHz at 120 BPM represents every MIDI tick exactly (25 samples/tick).
    static constexpr unsigned sync_reference_rate=48000;
    static constexpr double sync_samples_per_quarter=sync_reference_rate/2.;
    bool start(std::size_t track,std::vector<PlaybackMidiNote> notes,Sample length,std::uint64_t generation,std::vector<PlaybackMidiEvent> controls={},RiffPreviewOptions options={},std::uint64_t request_serial=0,std::vector<RiffPreviewVariation> variants={}){
        if((notes.empty()&&controls.empty())||length<=0||length>max_sample)return false;
        std::erase_if(owners_,[](const auto& owner){return owner->retired.load(std::memory_order_acquire);});
        if(owners_.size()>=4)return false;
        auto plan=std::make_unique<Plan>();plan->track=track;plan->length=length;plan->generation=generation;plan->options=options;plan->request_serial=request_serial;
        plan->stateful=!controls.empty()||std::ranges::any_of(notes,[](const auto& note){return note.role!=NoteRole::music||note.service;});for(auto& variation:variants){auto prepared=std::make_unique<MidiPlayback>();prepared->prepare(std::move(variation.notes),controls);plan->variants.push_back({variation.first_cycle,std::move(prepared)});}
        plan->playback.prepare(std::move(notes),std::move(controls));auto* next=plan.get();owners_.push_back(std::move(plan));retire(pending_.exchange(next,std::memory_order_acq_rel));return true;
    }
    void stop() noexcept{retire(pending_.exchange(&stopToken_,std::memory_order_acq_rel));}
    RiffPreviewState state() const noexcept{
        const auto* next=pending_.load(std::memory_order_acquire);
        if(next)return next==&stopToken_?RiffPreviewState{}:RiffPreviewState{true,true,0.};
        const auto value=state_.load(std::memory_order_acquire);
        return {(value&playing_bit)!=0,(value&waiting_bit)!=0,static_cast<double>(value&progress_mask)/progress_mask};
    }
    bool playing() const noexcept{return state().playing;}
    // Called only when the device is quiescent (prepare/reset).
    void reset() noexcept{pending_.store(nullptr,std::memory_order_relaxed);active_=nullptr;publish(false,false,0.);cancelled_=false;owners_.clear();}
    // The existing engine panic/graph replacement owns physical note cleanup.
    void discard() noexcept{retire(pending_.exchange(nullptr,std::memory_order_acq_rel));finish();}
    void invalidateTrack(std::size_t track) noexcept{retire(pending_.exchange(nullptr,std::memory_order_acq_rel));if(active_&&active_->track==track)finish();}
    // Explicit transport stop/seek/pause is distinguishable from a natural
    // project loop wrap. Clean up the audition in the next device chunk.
    void cancel_from_transport(std::uint64_t serial) noexcept{
        // A preview requested *after* this queued transport action is newer.
        // Retain it unless the control producer concurrently replaced it.
        auto* next=pending_.exchange(nullptr,std::memory_order_acq_rel);
        if(next){
            if(next==&stopToken_||next->request_serial>=serial){Plan* empty=nullptr;if(!pending_.compare_exchange_strong(empty,next,std::memory_order_acq_rel))retire(next);}
            else retire(next);
        }
        if(active_&&active_->request_serial<serial)cancelled_=true;
    }
    bool owns_controls(std::size_t track) const noexcept {
        return control_owner_&&*control_owner_==track;
    }
    template<class Allow,class Conflict,class Restore,class Fault> void render(std::vector<processing::MidiBuffer>& buffers,std::uint32_t frames,std::uint64_t generation,const RiffPreviewClock& clock,Allow allow,Conflict conflict,Restore restore,Fault fault) noexcept{
        control_owner_.reset();
        if(!active_&&!pending_.load(std::memory_order_acquire)){cancelled_=false;return;}
        // Publish the handoff before removing the pending pointer. The UI
        // timer must not see a false Stop while this callback adopts a plan.
        if(const auto* pending=pending_.load(std::memory_order_acquire);pending&&pending!=&stopToken_)
            publish(true,true,0.);
        auto* next=pending_.exchange(nullptr,std::memory_order_acquire);
        const auto valid=[&](const Plan& p){return p.generation==generation&&p.track<buffers.size()&&allow(p.track,p.options.sync,p.stateful);};
        auto clean=[&](Plan& p,std::uint32_t offset){
            // Old graph already panicked on generation change. Never inject old
            // track's Note Off into the new graph.
            if(!p.rendered||p.generation!=generation||p.track>=buffers.size())return true;
            processing::MidiBuffer temp;
            if(!p.current->render(p.position,1,false,temp,true))return false;
            for(auto event:temp.view()){event.offset=offset;if(!buffers[p.track].push(event))return false;}
            p.rendered=false;
            return true;
        };
        auto end=[&](std::uint32_t offset,bool replacing=false){
            const auto track=active_->track;
            const bool restore_authored=active_->rendered&&active_->stateful&&active_->options.sync&&active_->generation==generation;
            const bool ok=clean(*active_,offset)&&(!restore_authored||restore(track,*active_->current,clock.position+offset,offset,buffers[track]));finish(!replacing);
            if(!ok){buffers[track].clear();fault(track);}
            return ok;
        };
        // Validate the new request before retiring an otherwise valid old
        // plan; a rejected replacement must not silence an existing preview.
        if(next&&next!=&stopToken_&&(!valid(*next)||(clock.busy&&!next->options.sync))){retire(next);next=nullptr;}
        const bool replacing=next&&next!=&stopToken_;
        if(active_&&(next||cancelled_||!valid(*active_)||(!active_->options.sync&&clock.busy)||
                     (active_->options.sync&&active_->started&&!clock.playing)))end(0,replacing);
        cancelled_=false;
        if(replacing){active_=next;publish(true,true,0.);}
        if(!active_){publish(false,false,0.);return;}
        auto& p=*active_;
        std::uint32_t base{};
        if(p.options.sync){
            if(!clock.playing){publish(true,true,0.);return;}
            if(!std::isfinite(clock.quarter)||!std::isfinite(clock.quarters_per_frame)||clock.quarters_per_frame<=0.){end(0);return;}
            if(p.expected_transport>=0&&p.expected_transport!=clock.position){
                // A project loop starts a fresh phrase if Loop is enabled;
                // otherwise (including an unrelated discontinuity) stop.
                if(!p.options.loop||!clock.loop||p.expected_transport!=clock.loop->end||clock.position!=clock.loop->start){end(0);return;}
                if(!clean(p,0)){const auto track=p.track;finish();buffers[track].clear();fault(track);return;}
                p.position=0;p.cycle=0;p.origin_quarter=p.options.sync_origin_quarter.value_or(clock.quarter);p.start_quarter=clock.quarter;p.scheduled=p.started=true;
                if(p.options.sync_origin_quarter){const auto elapsed=(clock.quarter-p.origin_quarter)*sync_samples_per_quarter;p.cycle=static_cast<std::int64_t>(std::floor(elapsed/static_cast<double>(p.length)));p.position=static_cast<Sample>(std::clamp(std::llround(elapsed-static_cast<double>(p.cycle)*static_cast<double>(p.length)),0LL,static_cast<long long>(p.length-1)));}
                p.select_cycle();
            }
            p.expected_transport=clock.position+frames;
            if(!p.scheduled){
                p.start_quarter=clock.quarter;
                if(p.options.next_bar&&clock.meter.valid)p.start_quarter=p.options.sync_origin_quarter.value_or(clock.meter.bar_quarter+clock.meter.numerator*4./clock.meter.denominator);
                p.scheduled=true;
            }
            if(!p.started){
                const auto until=(std::max)(0.,(p.start_quarter-clock.quarter)/clock.quarters_per_frame);
                if(until>=frames-.5){publish(true,true,0.);return;}
                base=static_cast<std::uint32_t>(std::llround(until));
                // Quantize the launch to the closest actual device frame, not
                // a late UI timer; thereafter use absolute transport quarters.
                const auto launch=clock.quarter+base*clock.quarters_per_frame;
                p.origin_quarter=p.options.sync_origin_quarter.value_or(p.options.replace&&clock.meter.valid?clock.meter.bar_quarter:launch);
                const auto distance=(launch-p.origin_quarter)*sync_samples_per_quarter;
                const auto elapsed=std::abs(distance)<.5?0.:distance;
                p.cycle=static_cast<std::int64_t>(std::floor(elapsed/static_cast<double>(p.length)));
                p.position=static_cast<Sample>(std::clamp(std::llround(elapsed-static_cast<double>(p.cycle)*static_cast<double>(p.length)),0LL,static_cast<long long>(p.length-1)));
                p.select_cycle();
                p.started=true;
            }
        }else p.started=true;
        const double speed=p.options.sync?clock.quarters_per_frame*sync_samples_per_quarter:1.;
        // Bounded by physical frames; a pathological sub-frame riff cannot
        // spin or flood the callback. Reject it instead of stretching it.
        if(static_cast<double>(p.length)/speed<1.){const auto track=p.track;end(base);fault(track);return;}
        auto phase=[&](std::uint32_t at){return p.options.sync?
            (clock.quarter+at*clock.quarters_per_frame-p.origin_quarter)*sync_samples_per_quarter-static_cast<double>(p.cycle)*static_cast<double>(p.length):static_cast<double>(p.position);};
        if(p.options.sync){
            const auto span=p.options.loop?frames-base:static_cast<std::uint32_t>(std::clamp(std::llround((static_cast<double>(p.length)-phase(base))/speed),0LL,static_cast<long long>(frames-base)));
            // A short one-shot may finish before a later arranged event in
            // this same callback. The exclusive window includes cleanup at
            // its last frame, not unrelated MIDI after it.
            if(span&&conflict(p.track,clock.position+base,clock.position+base+span)){end(base);return;}
        }
        // Each segment uses the *same* prepared playback scheduler as clips.
        // In Sync its reference offsets are projected back into device frames.
        // The absolute musical origin avoids per-repeat rounding drift across
        // fractional sample lengths and tempo changes.
        for(std::uint32_t segments=0;base<frames;++segments){
            if(segments>frames){const auto track=p.track;finish();buffers[track].clear();fault(track);return;}
            const double head=phase(base);
            const double until=(static_cast<double>(p.length)-head)/speed;
            const bool boundary=until<=static_cast<double>(frames-base)+.5;
            const auto count=boundary?static_cast<std::uint32_t>(std::clamp(std::llround(until),0LL,static_cast<long long>(frames-base))):frames-base;
            if(count){
                // Exclusive virtual endpoint: retain events whose nearest
                // physical frame belongs to the next device chunk instead of
                // rounding them to the last frame of this chunk.
                const auto exclusive=std::ceil(head+(static_cast<double>(count)-.5)*speed);
                const auto end_pos=boundary?p.length:static_cast<Sample>(std::clamp(exclusive,static_cast<double>(p.position),static_cast<double>(p.length)));
                if(end_pos>p.position){
                    if(base==0&&p.options.sync&&p.stateful)control_owner_=p.track;
                    processing::MidiBuffer temp;
                    if(!p.current->render(p.position,static_cast<std::uint32_t>(end_pos-p.position),true,temp)){const auto track=p.track;finish();buffers[track].clear();fault(track);return;}
                    for(auto event:temp.view()){
                        const auto offset=std::clamp(std::llround((static_cast<double>(p.position)+event.offset-head)/speed),0LL,static_cast<long long>(count-1));
                        event.offset=base+static_cast<std::uint32_t>(offset);
                        if(!buffers[p.track].push(event)){const auto track=p.track;finish();buffers[track].clear();fault(track);return;}
                    }
                    p.position=end_pos;p.rendered=true;
                }
                base+=count;
            }
            if(boundary&&base<frames){
                if(!p.options.loop){end(base);return;}
                if(!clean(p,base)){const auto track=p.track;finish();buffers[track].clear();fault(track);return;}
                p.position=0;++p.cycle;p.select_cycle();
            }
        }
        // At an exact physical chunk boundary, Note Off/reset is emitted at
        // offset zero of the next chunk before restarting; no dropped sample.
        const auto rendered_phase=p.options.sync?phase(frames):static_cast<double>(p.position);
        const auto length=static_cast<double>(p.length);
        publish(true,false,p.options.loop&&p.position==p.length?0.:rendered_phase/length);
    }
private:
    static constexpr std::uint32_t playing_bit=1u<<31,waiting_bit=1u<<30,progress_mask=(1u<<30)-1;
    void publish(bool playing,bool waiting,double progress) noexcept{
        state_.store((playing?playing_bit:0u)|(waiting?waiting_bit:0u)|static_cast<std::uint32_t>(std::clamp(progress,0.,1.)*progress_mask),std::memory_order_release);
    }
    void retire(Plan* plan) noexcept{if(plan&&plan!=&stopToken_)plan->retired.store(true,std::memory_order_release);}
    void finish(bool publishStop=true) noexcept{auto* old=active_;active_=nullptr;if(publishStop)publish(false,false,0.);retire(old);}
    std::vector<std::unique_ptr<Plan>> owners_;Plan stopToken_;std::atomic<Plan*> pending_{};Plan* active_{};std::atomic<std::uint32_t> state_{};bool cancelled_{};
    std::optional<std::size_t> control_owner_; // Device chunk, even if a one-shot retires before its end.

};
} // namespace mrs::audio
