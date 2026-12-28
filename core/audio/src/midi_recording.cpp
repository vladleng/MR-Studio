#include <mrs/midi_recording.hpp>
#include <algorithm>
#include <chrono>
namespace mrs::audio {
std::uint64_t midi_clock_ns() noexcept {return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
Sample midi_record_sample(Sample head,Sample start,std::uint64_t now,std::uint64_t stamp,std::uint32_t rate) noexcept {
    if(!stamp||stamp>=now)return head;
    const auto elapsed=static_cast<long double>(now-stamp)*rate/1000000000.L;
    return head-std::min(head-start,static_cast<Sample>(std::min(elapsed,static_cast<long double>(max_sample))));
}
MidiRecorder::MidiRecorder(Sample start,std::size_t note_limit,std::size_t event_limit,std::vector<std::uint16_t> existing_keys,
                           std::optional<LoopRange> loop,std::optional<MidiControllerWriteSpec> controller):start_(start),loop_(loop),controller_(std::move(controller)),end_(start),entries_(capacity),note_limit_(note_limit),event_limit_(event_limit){
    if(controller_){
        if(!controller_->key.valid()||controller_->begin<0||controller_->end<=controller_->begin||!controller_->rate||!controller_->matches(controller_->initial))
            throw std::invalid_argument("invalid MIDI controller write target");
        controller_held_=controller_->initial;
    }
    if (loop_ && (loop_->start < start_ || loop_->end <= loop_->start || loop_->end > max_sample))
        throw std::invalid_argument("invalid MIDI recording loop");
    if (loop_) {
        replay_.reserve(capacity);
        replay_note_origin_.fill(-1);
    }
    std::sort(existing_keys.begin(),existing_keys.end());
    existing_keys.erase(std::unique(existing_keys.begin(),existing_keys.end()),existing_keys.end());
    if((!note_limit&&!controller_)||note_limit>max_take_notes)
        throw std::invalid_argument("no MIDI recording capacity: invalid take note budget");
    if(event_limit>max_take_events)
        throw std::invalid_argument("no MIDI recording capacity: invalid take event budget");
    if(existing_keys.size()>max_controller_keys)
        throw std::invalid_argument("no MIDI recording capacity: controller key budget exceeded");
    key_count_=existing_keys.size();std::copy(existing_keys.begin(),existing_keys.end(),keys_.begin());
}
void MidiRecorder::capture(Sample sample,processing::MidiEvent event,const std::optional<RiffNoteHarmony>& source,bool service) noexcept {
    if(fault_)return;
    if(controller_){
        if(!controller_->matches(event)||controller_timeline(sample)<controller_->begin||controller_timeline(sample)>=controller_->end)return;
        if(controller_timeline(sample)>=controller_->end)return;
    }
    if(count_==entries_.size()){fail();return;}
    if(event.kind==processing::MidiKind::note_on){if(note_count_==note_limit_){fail();return;}const auto key=static_cast<std::size_t>(event.channel)*128+event.data1;if(!held_[key]){if(held_count_==128){fail();return;}held_[key]=true;++held_count_;}++note_count_;}
    else if(event.kind!=processing::MidiKind::note_off){if(event_count_>=event_limit_){fail();return;}const auto key=static_cast<std::uint16_t>((static_cast<int>(event.kind)*16+event.channel)*128+((event.kind==processing::MidiKind::cc||event.kind==processing::MidiKind::poly_pressure)?event.data1:0));const auto end=keys_.begin()+static_cast<std::ptrdiff_t>(key_count_);if(std::find(keys_.begin(),end,key)==end){if(key_count_==keys_.size()){fail();return;}keys_[key_count_++]=key;}++event_count_;}
    if(event.kind==processing::MidiKind::note_off){auto& held=held_[static_cast<std::size_t>(event.channel)*128+event.data1];if(held){held=false;--held_count_;}}
    if(event.kind==processing::MidiKind::cc&&(event.data1==120||event.data1==123))for(std::size_t n=0;n<128;++n){auto& held=held_[event.channel*128+n];if(held){held=false;--held_count_;}}
    if(controller_){if(controller_first_<0)controller_first_=sample;controller_last_=sample;controller_held_=event;}
    if (!controller_&&loop_ && sample>=loop_->start) schedule_replay(sample,event);
    entries_[count_++]={std::max(start_,sample),event,false,source,service};published_.store(count_,std::memory_order_release);
}
void MidiRecorder::schedule_replay(Sample sample,processing::MidiEvent event) noexcept {
    using processing::MidiKind;
    const auto width=loop_->end-loop_->start;
    const auto pass=(sample-loop_->start)/width;
    const auto key=static_cast<std::size_t>(event.channel)*128+event.data1;
    if (event.kind==MidiKind::note_on) replay_note_origin_[key]=pass;
    if (event.kind==MidiKind::note_off) {
        const bool paired=replay_note_origin_[key]==pass;
        replay_note_origin_[key]=-1;
        if (!paired) return;
    }
    // Each captured event first plays on the following pass. Its next
    // occurrence lives in a fixed-capacity heap ordered by the capture clock.
    replay_.push_back({sample+width,count_,event});
    std::push_heap(replay_.begin(),replay_.end());
}
bool MidiRecorder::replay(Sample position,std::uint32_t frames,bool wrap,processing::MidiBuffer& out) noexcept {
    using processing::MidiKind;
    const auto width=loop_->end-loop_->start;
    const auto end=position+frames;
    bool ok=true;
    while (!replay_.empty() && replay_.front().next<end && ok) {
        std::pop_heap(replay_.begin(),replay_.end());
        auto& item=replay_.back();
        if (item.next<position) item.next+=((position-item.next+width-1)/width)*width;
        if (item.next>=end) {
            std::push_heap(replay_.begin(),replay_.end());
            continue;
        }
        auto event=item.event;
        event.offset=static_cast<std::uint32_t>(item.next-position);
        ok=out.push(event);
        const auto key=static_cast<std::size_t>(event.channel)*128+event.data1;
        if (event.kind==MidiKind::note_on) replay_held_.set(key);
        if (event.kind==MidiKind::note_off) replay_held_.reset(key);
        if (event.kind==MidiKind::cc && event.data1==64) replay_sustain_.set(event.channel,event.data2>=64);
        item.next+=width;
        std::push_heap(replay_.begin(),replay_.end());
    }
    // Close notes which the performer held across the seam, just as the
    // finalized clip does. Never send a channel-wide panic on ordinary wraps.
    if (wrap && replay_held_.any())
        for (std::size_t key=0;key<replay_held_.size()&&ok;++key)
            if (replay_held_.test(key))
                ok=out.push({frames-1,MidiKind::note_off,static_cast<std::uint8_t>(key/128),static_cast<std::uint8_t>(key%128),0});
    if (wrap && replay_sustain_.any())
        for (std::uint8_t channel=0;channel<16&&ok;++channel)
            if (replay_sustain_.test(channel)) ok=out.push({frames-1,MidiKind::cc,channel,64,0});
    if (wrap || !ok) { replay_held_.reset(); replay_sustain_.reset(); }
    if (!ok) replay_.clear();
    return ok;
}
void MidiRecorder::cut(Sample sample) noexcept {if(controller_){if(controller_->mode==MidiControllerWriteMode::touch)controller_last_=-1;return;}if(count_==entries_.size()){fail();return;}if(event_count_+16>event_limit_){fail();return;}event_count_+=16;held_.fill(false);held_count_=0;entries_[count_++]={std::max(start_,sample),{},true};published_.store(count_,std::memory_order_release);}
Sample MidiRecorder::controller_timeline(Sample absolute)const noexcept{
    return loop_&&absolute>=loop_->end?loop_->start+(absolute-loop_->start)%(loop_->end-loop_->start):absolute;
}
bool MidiRecorder::controller_active(Sample absolute)const noexcept{
    if(!controller_||fault_||absolute<start_)return false;
    const auto timeline=controller_timeline(absolute);
    if(timeline<controller_->begin||timeline>=controller_->end)return false;
    if(controller_->mode==MidiControllerWriteMode::write)return true;
    if(controller_first_<0||controller_last_<0||absolute<controller_first_)return false;
    return controller_->mode==MidiControllerWriteMode::latch||absolute<=controller_last_+static_cast<Sample>(controller_->rate)*150/1000;
}
bool MidiRecorder::owns_controller(processing::MidiEvent e,Sample absolute,int mapped)const noexcept{return controller_active(absolute)&&controller_->matches(e,mapped);}
processing::MidiEvent MidiRecorder::controller_value(int mapped)const noexcept{auto value=controller_held_;if(mapped>=0)value.channel=static_cast<std::uint8_t>(mapped);value.offset=0;return value;}
std::vector<MidiControllerPunch> MidiRecorder::controller_punches(const Timeline& time,bool preview)const{
    if(!controller_)return {};
    const auto& spec=*controller_;const auto head=end();
    const auto count=preview?published_.load(std::memory_order_acquire):count_;
    if(head<=start_)return {};
    auto events=std::vector<Entry>(entries_.begin(),entries_.begin()+static_cast<std::ptrdiff_t>(count));
    std::erase_if(events,[&](const auto& e){return e.cut||!spec.matches(e.event)||e.sample>=head;});
    std::stable_sort(events.begin(),events.end(),[](const auto& a,const auto& b){return a.sample<b.sample;});
    const auto width=loop_?loop_->end-loop_->start:Sample{0};
    const auto pass=[&](Sample x){return loop_&&x>=loop_->start?(x-loop_->start)/width:Sample{0};};
    std::vector<MidiControllerPunch> result;
    const auto window=[&](Sample first,Sample last){
        first=std::max(first,start_);last=std::min(last,head);if(first>=last)return;
        // Only passes containing input, the final partial pass and the last
        // full pass in each gap can affect the final result. Avoid iteration
        // across hours of very short loops.
        std::vector<Sample> passes{pass(first),pass(last-1)};
        for(const auto& e:events)if(e.sample>=first&&e.sample<last)passes.push_back(pass(e.sample));
        std::ranges::sort(passes);passes.erase(std::unique(passes.begin(),passes.end()),passes.end());
        auto ordered=passes;for(std::size_t n=1;n<passes.size();++n)if(passes[n]>passes[n-1]+1)ordered.push_back(passes[n]-1);
        std::ranges::sort(ordered);
        for(const auto k:ordered){
            const auto shift=k*width;
            auto left=std::max(first,spec.begin+shift),right=std::min(last,spec.end+shift);
            if(loop_){left=std::max(left,loop_->start+shift);right=std::min(right,loop_->end+shift);}
            if(left>=right)continue;
            const auto begin=time.to_ticks(left-shift),finish=std::max(begin,time.to_ticks(right-1-shift));
            MidiControllerPunch punch{begin,finish,{}};
            auto at=std::lower_bound(events.begin(),events.end(),left,[](const auto& e,Sample x){return e.sample<x;});
            auto value=at!=events.begin()?std::prev(at)->event:spec.initial;
            const auto put=[&](Sample sample,processing::MidiEvent e){MidiChannelEvent point{new_id(),std::clamp(time.to_ticks(sample-shift),begin,finish),static_cast<int>(e.kind),e.channel,e.data1,e.data2};if(!punch.events.empty()&&punch.events.back().start==point.start)punch.events.back()=point;else punch.events.push_back(std::move(point));};
            put(left,value);
            for(;at!=events.end()&&at->sample<right;++at){value=at->event;put(at->sample,value);}
            if(punch.events.back().start<finish)put(right-1,value);
            result.push_back(std::move(punch));
        }
    };
    if(spec.mode==MidiControllerWriteMode::write)window(start_,head);
    else if(!events.empty()&&spec.mode==MidiControllerWriteMode::latch)window(events.front().sample,head);
    else if(!events.empty()){
        const auto idle=static_cast<Sample>(spec.rate)*150/1000;
        auto first=events.front().sample,last=first+idle;
        for(const auto& e:events){if(e.sample>last){window(first,last);first=e.sample;}last=e.sample+idle;}
        window(first,last);
    }
    return result;
}
MidiClip MidiRecorder::finish(const Timeline& time) const {return materialize(time,count_,end());}
MidiClip MidiRecorder::preview(const Timeline& time) const {const auto count=published_.load(std::memory_order_acquire);return materialize(time,count,end());}
MidiClip MidiRecorder::materialize(const Timeline& time,std::size_t count,Sample head) const {
    using processing::MidiKind;
    MidiClip clip;clip.start=time.to_ticks(start_);clip.length=std::max<Tick>(1,time.to_ticks(loop_ ? std::min(head,loop_->end) : head)-clip.start);
    auto entries=std::vector<Entry>(entries_.begin(),entries_.begin()+static_cast<std::ptrdiff_t>(count));
    std::stable_sort(entries.begin(),entries.end(),[](const auto& a,const auto& b){return a.sample<b.sample;});
    std::array<std::optional<std::size_t>,2048> open{};
    const auto close=[&](std::size_t key,Tick tick){if(open[key]){auto& note=clip.notes[*open[key]];note.length=std::max<Tick>(0,tick-note.start);open[key].reset();}};
    const auto loop_length = loop_ ? loop_->end-loop_->start : 0;
    const auto pass_at = [&](Sample sample) { return loop_ && sample>=loop_->start ? (sample-loop_->start)/loop_length : Sample{0}; };
    const auto sample_at = [&](Sample sample, Sample pass) { return sample-pass*loop_length; };
    const auto tick_at = [&](Sample sample) { return std::clamp(time.to_ticks(sample)-clip.start,Tick{0},clip.length); };
    Sample pass{};
    for(const auto& entry:entries){
        const auto entry_pass = pass_at(entry.sample);
        if (entry_pass != pass) {
            for (std::size_t key=0; key<open.size(); ++key) close(key,clip.length);
            pass = entry_pass;
        }
        const auto& e=entry.event;
        const auto tick=tick_at(sample_at(entry.sample,pass));
        const auto key=static_cast<std::size_t>(e.channel)*128+e.data1;
        if(entry.cut){for(std::size_t k=0;k<open.size();++k)close(k,tick);for(int ch=0;ch<16;++ch){bool held=false;for(const auto& ce:clip.events)if(ce.kind==2&&ce.channel==ch&&ce.data1==64)held=ce.data2>=64;if(held)clip.events.push_back({new_id(),tick,2,ch,64,0});}continue;}
        if(e.kind==MidiKind::note_on){close(key,tick);open[key]=clip.notes.size();clip.notes.push_back({new_id(),tick,1,e.data1,e.data2,e.channel,entry.riff_service,false,entry.riff_source});}
        else if(e.kind==MidiKind::note_off)close(key,tick);
        else {clip.events.push_back({new_id(),tick,static_cast<int>(e.kind),e.channel,e.data1,e.data2});if(e.kind==MidiKind::cc&&(e.data1==120||e.data1==123))for(std::size_t pitch=0;pitch<128;++pitch)close(e.channel*128+pitch,tick);}
    }
    const auto stop_tick = pass_at(head)==pass ? tick_at(sample_at(head,pass)) : clip.length;
    for(std::size_t key=0;key<open.size();++key)close(key,stop_tick);
    if (loop_) {
        std::stable_sort(clip.notes.begin(),clip.notes.end(),[](const auto& a,const auto& b){return a.start<b.start;});
        std::stable_sort(clip.events.begin(),clip.events.end(),[](const auto& a,const auto& b){return a.start<b.start;});
    }
    std::erase_if(clip.notes,[](const auto& note){return note.length==0;});
    if(std::ranges::any_of(clip.notes,[](const auto& note){return note.riff_source.has_value();}))
        for(auto& note:clip.notes)if(!note.riff_source&&!note.service)note.riff_literal=true;
    // Release retained sustain at take end, including unplug/Stop with held pedal.
    for(int channel=0;channel<16;++channel){bool sustain=false;for(const auto& e:clip.events)if(e.channel==channel&&e.kind==2&&e.data1==64)sustain=e.data2>=64;if(sustain)clip.events.push_back({new_id(),clip.length,2,channel,64,0});}
    return clip;
}
}
