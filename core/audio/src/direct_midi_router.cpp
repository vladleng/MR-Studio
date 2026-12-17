#include <mrs/direct_midi_router.hpp>

#include <algorithm>
#include <cstdlib>

namespace mrs::audio {
namespace {
using Kind = processing::MidiKind;
constexpr std::uint64_t chord_window_ns = 45'000'000;
}

void DirectMidiRouter::reset() noexcept {
    held_.fill(0); velocities_.fill(0); ignored_.fill(false); retrigger_.fill(false);
    for (auto& stack : stacks_) stack.clear();
    frame_.fill(-1);
    gesture_.reset(); pending_.reset(); distinct_ = 0; sustain_ = reframe_ = false;
}

bool DirectMidiRouter::owns(std::size_t voice, int pitch) const {
    const auto& stack=stacks_[voice];
    return std::find(stack.begin(),stack.end(),pitch)!=stack.end();
}

void DirectMidiRouter::note(std::size_t voice, int pitch, bool on, std::vector<DirectMidiEvent>& output) const {
    const auto velocity=on?std::max<std::uint8_t>(velocities_[static_cast<std::size_t>(pitch)],1):std::uint8_t{};
    output.push_back({voice,{0,on?Kind::note_on:Kind::note_off,static_cast<std::uint8_t>(voice),
                      static_cast<std::uint8_t>(pitch),velocity}});
}

void DirectMidiRouter::push(std::size_t voice, int pitch, std::vector<DirectMidiEvent>& output) {
    auto& stack=stacks_[voice];
    const auto existing=std::find(stack.begin(),stack.end(),pitch);
    if(existing==stack.end())note(voice,pitch,true,output);
    else stack.erase(existing);
    stack.push_back(pitch);
}

void DirectMidiRouter::remove(std::size_t voice, int pitch, std::vector<DirectMidiEvent>& output) {
    if(!owns(voice,pitch))return;
    note(voice,pitch,false,output);
    std::erase(stacks_[voice],pitch);
    if(frame_[voice]==pitch)frame_[voice]=-1;
}

DirectMidiRouter::Frame DirectMidiRouter::distribution() const {
    Frame result{-1,-1,-1,-1};
    std::array<int,pitch_count> sorted{};
    std::size_t count{};
    for(int pitch=pitch_count-1;pitch>=0;--pitch)
        if(held_[static_cast<std::size_t>(pitch)])sorted[count++]=pitch;
    const auto use=std::min(count,voice_count);
    if(mode_==DirectMidiDistribution::bottom_up)
        std::copy_n(sorted.begin()+static_cast<std::ptrdiff_t>(count-use),use,
                    result.begin()+static_cast<std::ptrdiff_t>(voice_count-use));
    else if(mode_==DirectMidiDistribution::fill_four&&count==1)result.fill(sorted[0]);
    else if(mode_==DirectMidiDistribution::fill_four&&count==2)result={sorted[0],sorted[0],sorted[1],sorted[1]};
    else if(mode_==DirectMidiDistribution::fill_four&&count==3)result={sorted[0],sorted[1],sorted[2],sorted[2]};
    else std::copy_n(sorted.begin(),use,result.begin());
    return result;
}

void DirectMidiRouter::reconcile(std::vector<DirectMidiEvent>& output) {
    if(reframe_){
        const auto desired=distribution();
        for(std::size_t voice=0;voice<voice_count;++voice)
            if(frame_[voice]>=0&&frame_[voice]!=desired[voice])remove(voice,frame_[voice],output);
        for(std::size_t voice=0;voice<voice_count;++voice)
            if(desired[voice]>=0)push(voice,desired[voice],output);
        frame_=desired;
        for(std::size_t pitch=0;pitch<held_.size();++pitch)
            ignored_[pitch]=held_[pitch]&&std::find(desired.begin(),desired.end(),static_cast<int>(pitch))==desired.end();
        reframe_=false;
    }

    for(std::size_t pitch=0;pitch<held_.size();++pitch){
        if(!retrigger_[pitch])continue;
        retrigger_[pitch]=false;
        if(!held_[pitch])continue;
        for(std::size_t voice=0;voice<voice_count;++voice)if(owns(voice,static_cast<int>(pitch))){
            note(voice,static_cast<int>(pitch),false,output);
            note(voice,static_cast<int>(pitch),true,output);
            push(voice,static_cast<int>(pitch),output);
        }
    }
    if(!sustain_)
        for(std::size_t voice=0;voice<voice_count;++voice)
            for(std::size_t at=stacks_[voice].size();at>0;--at){
                const auto pitch=stacks_[voice][at-1];
                if(!held_[static_cast<std::size_t>(pitch)])remove(voice,pitch,output);
            }

    std::array<bool,voice_count> used{};
    for(int pitch=pitch_count-1;pitch>=0;--pitch){
        const auto key=static_cast<std::size_t>(pitch);
        if(!held_[key]||ignored_[key]||
           std::any_of(stacks_.begin(),stacks_.end(),[pitch](const auto& stack){
               return std::find(stack.begin(),stack.end(),pitch)!=stack.end();
           }))continue;
        std::optional<std::size_t> best;
        int distance=pitch_count+1;
        for(std::size_t voice=0;voice<voice_count;++voice)if(!used[voice]&&!stacks_[voice].empty()){
            const auto candidate=std::abs(pitch-stacks_[voice].back());
            if(candidate<distance){distance=candidate;best=voice;}
        }
        if(!best)for(std::size_t i=0;i<voice_count;++i){
            const auto voice=mode_==DirectMidiDistribution::bottom_up?voice_count-1-i:i;
            if(!used[voice]){best=voice;break;}
        }
        if(best){push(*best,pitch,output);used[*best]=true;}
        else ignored_[key]=true;
    }
}

void DirectMidiRouter::flush(std::vector<DirectMidiEvent>& output) {
    if(!pending_)return;
    pending_.reset();
    reconcile(output);
}

void DirectMidiRouter::input(processing::MidiEvent event, std::uint64_t time_ns, std::vector<DirectMidiEvent>& output) {
    if(event.data1>=pitch_count || event.data2>=pitch_count || event.channel>=16)return;
    if(pending_&&*pending_!=time_ns)flush(output);
    const auto key=event.data1;
    const auto within_gesture=gesture_&&time_ns>=*gesture_&&time_ns-*gesture_<=chord_window_ns;
    if(event.kind==Kind::note_on&&event.data2){
        if(!held_[key]){
            if(!distinct_){gesture_=time_ns;reframe_=true;frame_.fill(-1);}
            else if(within_gesture)reframe_=true;
            else gesture_.reset();
            ignored_[key]=false;
            ++distinct_;
            for(std::size_t voice=0;voice<voice_count;++voice)
                retrigger_[key]=retrigger_[key]||owns(voice,key);
        }
        if(held_[key]<255)++held_[key];
        velocities_[key]=event.data2;
        pending_=time_ns;
        return;
    }
    if(event.kind==Kind::note_on||event.kind==Kind::note_off){
        if(!held_[key])return;
        if(!--held_[key]){--distinct_;ignored_[key]=false;if(within_gesture)reframe_=true;}
        pending_=time_ns;
        return;
    }
    flush(output);
    if(event.kind==Kind::cc&&key==64){
        sustain_=event.data2>=64;
        if(!sustain_)reconcile(output);
    }
    const bool clear=event.kind==Kind::cc&&(key==120||key==123);
    for(std::size_t voice=0;voice<voice_count;++voice){
        event.channel=static_cast<std::uint8_t>(voice);
        if(clear&&sustain_)output.push_back({voice,{event.offset,Kind::cc,event.channel,64,0}});
        output.push_back({voice,event});
    }
    if(clear)reset();
}
}
