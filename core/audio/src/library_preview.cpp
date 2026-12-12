#include <mrs/library_preview.hpp>
#include <mrs/audio.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace mrs::audio {
LibraryPreviewStream::LibraryPreviewStream()
    :thread_([this](std::stop_token stop){worker(stop);}){}
LibraryPreviewStream::~LibraryPreviewStream(){
    stop();
    thread_.request_stop();
    wake_.notify_all();
    if(thread_.joinable())thread_.join();
}
void LibraryPreviewStream::play(std::filesystem::path path,std::uint32_t rate,double fraction){
    if(path.empty()||rate<8000||rate>768000||!std::isfinite(fraction))
        throw std::invalid_argument("Invalid MR Library preview request");
    fraction=std::clamp(fraction,0.,.999999);
    submit({0,std::move(path),rate,fraction});
}
std::uint64_t LibraryPreviewStream::play(PreviewRange range,std::uint32_t rate){
    if(!range.prepare||range.first<0||range.end<=range.first||!rate||
       !std::isfinite(range.semitones)||std::abs(range.semitones)>48.)
        throw std::invalid_argument("Invalid editor preview range");
    return submit({0,{},rate,0,std::move(range)});
}
void LibraryPreviewStream::retune(double semitones) noexcept {
    if(std::isfinite(semitones)&&std::abs(semitones)<=48.)
        targetSpeed_.store(static_cast<float>(std::exp2(semitones/12.)),std::memory_order_release);
}
std::uint64_t LibraryPreviewStream::submit(Request request){
    cancellation_.request_stop();
    cancellation_=std::stop_source{};
    request.stop=cancellation_.get_token();
    const auto gen=generation_.fetch_add(1,std::memory_order_acq_rel)+1;
    active_.store(0,std::memory_order_release);
    retune(request.range.semitones);
    position_.store(0,std::memory_order_relaxed);
    length_.store(0,std::memory_order_relaxed);
    finished_.store(0,std::memory_order_relaxed);
    failed_.store(0,std::memory_order_relaxed);
    {
        std::lock_guard lock(mutex_);
        request.generation=gen;
        editor_.store(request.range.prepare?gen:0,std::memory_order_release);
        request_=std::move(request);
        active_.store(gen,std::memory_order_release);
    }
    wake_.notify_all();
    return gen;
}
void LibraryPreviewStream::cancel_editor() noexcept {
    // RT path: only invalidate the matching generation. No worker signalling.
    auto gen=editor_.load(std::memory_order_acquire);
    if(gen)active_.compare_exchange_strong(gen,0,std::memory_order_acq_rel);
}
void LibraryPreviewStream::stop() noexcept {
    cancellation_.request_stop();
    active_.store(0,std::memory_order_release);
    generation_.fetch_add(1,std::memory_order_acq_rel);
    wake_.notify_all();
}
LibraryPreviewStream::Status LibraryPreviewStream::status() const noexcept {
    const auto total=length_.load(std::memory_order_relaxed);
    const auto now=position_.load(std::memory_order_relaxed);
    return {active_.load(std::memory_order_acquire)!=0,
            total?static_cast<float>(std::min(1.,static_cast<double>(now)/static_cast<double>(total))):0.f,
            failed_.load(std::memory_order_acquire)!=0&&
            failed_.load(std::memory_order_acquire)==generation_.load(std::memory_order_acquire)};
}
void LibraryPreviewStream::mix(float* output,std::uint32_t frames,std::uint32_t channels,bool allowed,
    std::span<const std::size_t> outputs,const float* envelope,float level) noexcept {
    if(!allowed){active_.store(0,std::memory_order_release);return;}
    const auto gen=active_.load(std::memory_order_acquire);
    if(!gen||!output||!channels)return;
    std::uint64_t consumed=read_.load(std::memory_order_relaxed);
    const auto produced=write_.load(std::memory_order_acquire);
    // The single producer publishes generations in order. Skip a full stale
    // queue in logarithmic work instead of scanning 32768 frames on seek.
    auto first=consumed,last=produced;
    while(first<last){
        const auto middle=first+(last-first)/2;
        if(ring_[static_cast<std::size_t>(middle%ringSize)].generation<gen)first=middle+1;
        else last=middle;
    }
    consumed=first;
    std::uint64_t advanced{};
    const auto header=consumed<produced?ring_[consumed%ringSize]:Frame{};
    const bool held=header.generation==gen&&header.count!=0;
    const auto target=held?targetSpeed_.load(std::memory_order_acquire):1.f;
    if(held&&cursor_.generation!=gen)cursor_={gen,0.,1.,0.,0.f,0};
    // The consumer pins read_ at the attack until release. Publication of
    // write_ covers the whole loop, so neither wrap nor retune needs I/O.
    const auto sampleAt=[&](double position){
        const auto index=static_cast<std::uint32_t>(position);
        const auto next=index+1<header.count?index+1:header.loopStart;
        const auto& a=ring_[(consumed+index)%ringSize];
        const auto& b=ring_[(consumed+next)%ringSize];
        const auto t=static_cast<float>(position-index);
        return Frame{gen,a.left+(b.left-a.left)*t,a.right+(b.right-a.right)*t};
    };
    for(std::uint32_t i=0;i<frames;++i){
        if(consumed==produced)break;
        Frame frame;
        if(held){
            auto& c=cursor_;
            const float step=1.f/static_cast<float>(header.ramp);
            if(target==0.f){
                c.gain=std::max(0.f,c.gain-step);
                if(c.gain<=0.f){consumed+=header.count;break;}
            }else{
                c.gain=std::min(1.f,c.gain+step);
                c.speed+=(target-c.speed)*(3.0/header.ramp);
            }
            if(target>0.f&&target!=1.f&&c.position<header.loopStart){
                c.crossfadeLeft=header.ramp;c.join=c.position;c.position=header.loopStart;
            }
            frame=sampleAt(c.position);
            if(c.crossfadeLeft){
                const auto attack=sampleAt(c.join);
                const auto t=1.f-static_cast<float>(c.crossfadeLeft)/header.ramp;
                frame.left=attack.left+(frame.left-attack.left)*t;
                frame.right=attack.right+(frame.right-attack.right)*t;
                --c.crossfadeLeft;
                c.join+=c.speed;
                if(c.join>=header.count)c.crossfadeLeft=0;
            }
            frame.left*=c.gain;frame.right*=c.gain;
            c.position+=c.speed;
            if(c.position>=header.count){
                const auto period=header.count-header.loopStart;
                c.position-=std::floor((c.position-header.loopStart)/period)*period;
            }
        }else{
            frame=ring_[consumed%ringSize];
            if(frame.generation!=gen)break;
            ++consumed;
        }
        const auto dest=static_cast<std::size_t>(i)*channels;
        const float gain=.65f*(envelope?envelope[i]:level);
        const auto add=[&](std::size_t channel,float value){
            if(channel<channels)output[dest+channel]=std::clamp(output[dest+channel]+value,-1.f,1.f);
        };
        if(channels==1||outputs.size()==1)
            add(outputs.empty()?0:outputs[0],(frame.left+frame.right)*(.5f*gain));
        else{
            add(outputs.empty()?0:outputs[0],frame.left*gain);
            add(outputs.empty()?1:outputs[1],frame.right*gain);
        }
        ++advanced;
    }
    read_.store(consumed,std::memory_order_release);
    if(generation_.load(std::memory_order_acquire)!=gen)return;
    position_.fetch_add(advanced,std::memory_order_relaxed);
    if((held&&consumed!=first)||(!held&&consumed==write_.load(std::memory_order_acquire)&&
       finished_.load(std::memory_order_acquire)==gen)){
        auto expected=gen;
        active_.compare_exchange_strong(expected,0,std::memory_order_acq_rel);
    }
}
void LibraryPreviewStream::prepare_hold(const Request& request,const AudioData& pcm,std::stop_token stop){
    const auto& range=request.range;
    const auto length=range.end-range.first;
    const auto rate=static_cast<Sample>(pcm.sample_rate);
    if(pcm.channels<1||pcm.channels>2||length<2)throw std::runtime_error("Invalid held note");
    const auto attack=std::min({length/3,rate*75/1000,static_cast<Sample>(ringSize/3)});
    const auto size=std::min({length-attack,rate*160/1000,static_cast<Sample>(ringSize/2)});
    const auto start=std::clamp(range.sustainCentre-size/2,range.first+attack,range.end-size);
    const auto fade=std::min(size/5,rate*16/1000);
    const auto read=[&](Sample first,Sample count){
        std::vector<float> data(static_cast<std::size_t>(count)*pcm.channels);
        if(count>0){
            if(pcm.file)pcm.file->read(first,data);
            else std::copy_n(pcm.samples.data()+static_cast<std::size_t>(first)*pcm.channels,data.size(),data.data());
        }
        return data;
    };
    auto onset=read(range.first,attack);
    auto body=read(start,size);
    const auto channels=pcm.channels;
    // Match the waveform at the seam in both channels before crossfading.
    Sample end=size;
    double lowest=std::numeric_limits<double>::max();
    if(fade>=16){
        const auto search=std::min(size/6,rate/65);
        for(Sample offset=0;offset<=search;++offset){
            double error=0.;
            for(Sample i=0;i<fade;i+=std::max<Sample>(1,fade/96)){
                for(std::uint32_t ch=0;ch<channels;++ch){
                    const auto delta=body[(size-offset-fade+i)*channels+ch]-body[i*channels+ch];
                    error+=static_cast<double>(delta)*delta;
                }
            }
            if(error<lowest){lowest=error;end=size-offset;}
        }
    }
    const auto join=std::min(attack/2,fade);
    const auto count=static_cast<std::uint64_t>(attack-join+end);
    auto write=write_.load(std::memory_order_relaxed);
    while(write-read_.load(std::memory_order_acquire)+count>ringSize){
        if(stop.stop_requested()||!active(request.generation))return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto value=[&](Sample i,std::uint32_t ch){
        if(i<attack-join)return onset[i*channels+ch];
        const auto j=i-(attack-join);
        const auto v=body[j*channels+ch];
        if(j<join){
            const auto t=static_cast<float>(j)/static_cast<float>(join);
            return onset[i*channels+ch]*(1.f-t)+v*t;
        }
        if(j>=end-fade){
            const auto k=j-(end-fade);
            const auto t=static_cast<float>(k)/static_cast<float>(fade);
            return v*(1.f-t)+body[k*channels+ch]*t;
        }
        return v;
    };
    for(std::uint64_t i=0;i<count;++i){
        const auto frame=static_cast<Sample>(i);
        ring_[(write+i)%ringSize]={request.generation,value(frame,0),value(frame,channels-1)};
    }
    auto& header=ring_[write%ringSize];
    header.count=static_cast<std::uint16_t>(count);
    header.loopStart=static_cast<std::uint16_t>(attack-join+fade);
    header.ramp=static_cast<std::uint16_t>(std::max<Sample>(4,rate*6/1000));
    if(active(request.generation)){
        length_.store(count,std::memory_order_release);
        write_.store(write+count,std::memory_order_release);
    }
}
void LibraryPreviewStream::worker(std::stop_token stop){
    std::uint64_t processed{};
    while(!stop.stop_requested()){
        Request request;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock,stop,[&]{return request_.generation!=processed;});
            if(stop.stop_requested())break;
            request=std::move(request_);
            processed=request.generation;
        }
        try{
            if(generation_.load(std::memory_order_acquire)!=request.generation)continue;
            if(!active(processed))continue;
            std::shared_ptr<const AudioData> pcm;
            WavFile disk;
            if(request.range.prepare){
                pcm=request.range.prepare(request.stop);
                if(!active(processed))continue;
                if(!pcm||pcm->sample_rate!=request.output_rate||request.range.end>pcm->frames())
                    throw std::runtime_error("Editor audio unavailable");
                if(request.range.sustainCentre>=0){
                    prepare_hold(request,*pcm,stop);
                    continue;
                }
                disk.frame_count=request.range.end-request.range.first;
                disk.channels=pcm->channels;
                disk.sample_rate=pcm->sample_rate;
            }else disk=inspect_wav(request.path);
            const auto& wav=disk;
            if(wav.channels<1||wav.channels>2||wav.frame_count<=0)
                throw std::runtime_error("Audition only supports mono/stereo WAV");
            // The transient drag changes only the worker's read position.
            // Neither analysis nor a new project render is needed to hear it.
            const auto speed=std::exp2(request.range.semitones/12.);
            const auto total=static_cast<std::uint64_t>(
                std::ceil(static_cast<double>(wav.frame_count)*request.output_rate/wav.sample_rate/speed));
            const auto first=static_cast<std::uint64_t>(request.fraction*total);
            if(generation_.load(std::memory_order_acquire)!=request.generation)continue;
            length_.store(total,std::memory_order_release);
            position_.store(first,std::memory_order_release);
            constexpr std::uint32_t blockFrames=4096;
            std::vector<float> cache(static_cast<std::size_t>(blockFrames)*wav.channels);
            std::uint64_t cacheBegin=0,cacheCount=0;
            auto sample=[&](std::uint64_t index,std::uint32_t channel)->float{
                if(index>=static_cast<std::uint64_t>(wav.frame_count))index=static_cast<std::uint64_t>(wav.frame_count-1);
                if(cacheCount==0||index<cacheBegin||index>=cacheBegin+cacheCount){
                    cacheBegin=index;
                    cacheCount=std::min<std::uint64_t>(blockFrames,
                        static_cast<std::uint64_t>(wav.frame_count)-cacheBegin);
                    const auto offset=request.range.first+static_cast<Sample>(cacheBegin);
                    auto block=std::span<float>(cache).first(static_cast<std::size_t>(cacheCount)*wav.channels);
                    if(!pcm)wav.read(offset,block);
                    else if(pcm->file)pcm->file->read(offset,block);
                    else std::copy_n(pcm->samples.data()+static_cast<std::size_t>(offset)*wav.channels,
                                     block.size(),block.data());
                }
                return cache[static_cast<std::size_t>(index-cacheBegin)*wav.channels+channel];
            };
            const auto ratio=static_cast<double>(wav.sample_rate)/request.output_rate*speed;
            for(std::uint64_t out=first;out<total&&!stop.stop_requested();){
                if(generation_.load(std::memory_order_acquire)!=request.generation||
                    active_.load(std::memory_order_acquire)!=request.generation)break;
                auto write=write_.load(std::memory_order_relaxed);
                if(write-read_.load(std::memory_order_acquire)>=ringSize){
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    continue;
                }
                const auto position=static_cast<double>(out)*ratio;
                const auto a=std::min<std::uint64_t>(
                    static_cast<std::uint64_t>(position),static_cast<std::uint64_t>(wav.frame_count-1));
                const auto b=std::min<std::uint64_t>(a+1,static_cast<std::uint64_t>(wav.frame_count-1));
                const auto blend=static_cast<float>(std::clamp(position-a,0.,1.));
                const auto interp=[&](std::uint32_t channel){
                    const float v0=sample(a,channel),v1=sample(b,channel);
                    const auto v=v0+(v1-v0)*blend;
                    return std::isfinite(v)?v:0.f;
                };
                Frame frame{request.generation,interp(0),0.f};
                frame.right=wav.channels==1?frame.left:interp(1);
                if(pcm){
                    const auto fade=std::max<std::uint64_t>(1,request.output_rate/500);
                    const auto gain=static_cast<float>(std::min({fade,out,total-1-out}))/static_cast<float>(fade);
                    frame.left*=gain;frame.right*=gain;
                }
                ring_[static_cast<std::size_t>(write%ringSize)]=frame;
                write_.store(write+1,std::memory_order_release);
                ++out;
            }
        }catch(const std::exception&){
            if(generation_.load(std::memory_order_acquire)==request.generation)
                failed_.store(request.generation,std::memory_order_release);
        }
        if(generation_.load(std::memory_order_acquire)==request.generation)
            finished_.store(request.generation,std::memory_order_release);
    }
}
} // namespace mrs::audio
