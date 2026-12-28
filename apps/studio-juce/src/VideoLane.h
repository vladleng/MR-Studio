#pragma once
#include <thread>
#include <mrs/library_preview.hpp>
#include <condition_variable>
#include <cstring>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <libavutil/display.h>
}

namespace ui {
class VideoReader {
    AVFormatContext* input{};
    AVCodecContext* decoder{};
    AVPacket* packet{};
    AVFrame* frame{};
    SwsContext* scaler{};
    int index{-1};
    int64_t origin{}, last{AV_NOPTS_VALUE};
    AVRational base{};
    int rotation{}; // Counterclockwise quarter turns from container display metadata.
    static void check(bool ok){if(!ok)throw std::runtime_error("Cannot decode video. Check file or Relink.");}
public:
    double duration{}, fps{};
    VideoReader()=default;
    VideoReader(const VideoReader&)=delete;
    ~VideoReader(){
        sws_freeContext(scaler);
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&decoder);
        avformat_close_input(&input);
    }
    // Analysis uses its own demuxer. Starting a child process here could
    // inherit an open staging file during a simultaneous master export.
    void readPeaks(const std::string& path,std::vector<float>& peaks,std::stop_token stop){
        check(juce::File::isAbsolutePath(juce::String::fromUTF8(path.c_str())));
        check(avformat_open_input(&input,path.c_str(),av_find_input_format("mov"),nullptr)>=0);
        check(avformat_find_stream_info(input,nullptr)>=0);
        for(unsigned j=0;j<input->nb_streams;++j)
            if(input->streams[j]->codecpar->codec_type==AVMEDIA_TYPE_AUDIO){index=int(j);break;}
        if(index<0)return;
        const auto* params=input->streams[index]->codecpar;
        auto* codec=avcodec_find_decoder(params->codec_id);
        check(codec!=nullptr);
        decoder=avcodec_alloc_context3(codec);
        check(decoder && avcodec_parameters_to_context(decoder,params)>=0 && avcodec_open2(decoder,codec,nullptr)>=0);
        packet=av_packet_alloc();frame=av_frame_alloc();
        check(packet && frame);
        int64_t cursor=0;
        while(!stop.stop_requested()){
            av_packet_unref(packet);
            const int result=av_read_frame(input,packet);
            if(result>=0 && packet->stream_index!=index)continue;
            check(avcodec_send_packet(decoder,result<0?nullptr:packet)>=0);
            while(!stop.stop_requested() && avcodec_receive_frame(decoder,frame)>=0){
                const auto fmt=static_cast<AVSampleFormat>(frame->format);
                const auto packed=av_get_packed_sample_fmt(fmt);
                const bool planar=av_sample_fmt_is_planar(fmt)!=0;
                const int channels=frame->ch_layout.nb_channels;
                check(frame->sample_rate>0 && channels>0);
                if(frame->best_effort_timestamp!=AV_NOPTS_VALUE){
                    const auto originTime=input->start_time==AV_NOPTS_VALUE?0:input->start_time;
                    cursor=av_rescale_q(frame->best_effort_timestamp,input->streams[index]->time_base,{1,frame->sample_rate})
                        -av_rescale_q(originTime,{1,AV_TIME_BASE},{1,frame->sample_rate});
                }
                for(int n=0;n<frame->nb_samples;++n,++cursor){
                    if(cursor<0)continue;
                    const auto bin=size_t(av_rescale_rnd(cursor,1000,frame->sample_rate,AV_ROUND_DOWN));
                    check(bin<86400000);
                    if(peaks.size()<=bin)peaks.resize(bin+1);
                    for(int ch=0;ch<channels;++ch){
                        const auto* data=frame->extended_data[planar?ch:0];
                        const int pos=planar?n:n*channels+ch;
                        float level{};
                        switch(packed){
                            case AV_SAMPLE_FMT_FLT:level=reinterpret_cast<const float*>(data)[pos];break;
                            case AV_SAMPLE_FMT_DBL:level=float(reinterpret_cast<const double*>(data)[pos]);break;
                            case AV_SAMPLE_FMT_S16:level=reinterpret_cast<const int16_t*>(data)[pos]/32768.f;break;
                            case AV_SAMPLE_FMT_S32:level=reinterpret_cast<const int32_t*>(data)[pos]/2147483648.f;break;
                            case AV_SAMPLE_FMT_S64:level=float(reinterpret_cast<const int64_t*>(data)[pos]/9223372036854775808.);break;
                            case AV_SAMPLE_FMT_U8:level=(int(data[pos])-128)/128.f;break;
                            default:return;
                        }
                        peaks[bin]=std::max(peaks[bin],std::min(1.f,std::abs(level)));
                    }
                }
            }
            if(result<0)break;
        }
    }
    void open(const std::string& path){
        const auto local=juce::String::fromUTF8(path.c_str());
        check(juce::File::isAbsolutePath(local) && juce::File(local).existsAsFile());
        check(avformat_open_input(&input,path.c_str(),av_find_input_format("mov"),nullptr)>=0);
        check(avformat_find_stream_info(input,nullptr)>=0);
        const AVCodec* codec{};
        index=av_find_best_stream(input,AVMEDIA_TYPE_VIDEO,-1,-1,&codec,0);
        check(index>=0 && codec);
        auto* s=input->streams[index];
        base=s->time_base;
        origin=s->start_time==AV_NOPTS_VALUE?0:s->start_time;
        if(const auto* sd=av_packet_side_data_get(s->codecpar->coded_side_data,s->codecpar->nb_coded_side_data,AV_PKT_DATA_DISPLAYMATRIX);
           sd&&sd->size>=9*sizeof(int32_t)){
            int32_t matrix[9];std::memcpy(matrix,sd->data,sizeof(matrix));
            const auto angle=av_display_rotation_get(matrix);
            if(std::isfinite(angle))rotation=(int(std::lround(angle/90.0))%4+4)%4;
        }
        fps=av_q2d(av_guess_frame_rate(input,s,nullptr));
        duration=s->duration>0?s->duration*av_q2d(base):input->duration/double(AV_TIME_BASE);
        check(fps>0 && fps<=1000 && duration>0 && duration<8640000);
        decoder=avcodec_alloc_context3(codec);
        check(decoder && avcodec_parameters_to_context(decoder,s->codecpar)>=0);
        decoder->thread_count=2;
        check(avcodec_open2(decoder,codec,nullptr)>=0);
        frame=av_frame_alloc();packet=av_packet_alloc();
        check(frame && packet);
    }
    std::string signature()const{
        std::string result;
        for(unsigned i=0;i<input->nb_streams;++i){
            const auto* stream=input->streams[i];
            const auto* par=stream->codecpar;
            for(int value:{int(par->codec_type),int(par->codec_id),par->width,par->height,par->format,
                          par->sample_rate,par->ch_layout.nb_channels,stream->time_base.num,stream->time_base.den,
                          par->extradata_size})
                result+=std::to_string(value)+":";
            if(par->extradata_size)result.append(reinterpret_cast<const char*>(par->extradata),par->extradata_size);
        }
        result+=std::to_string(rotation)+":";
        return result;
    }
    double originSeconds()const{return origin*av_q2d(base);}
    int quarterTurns()const{return rotation;}
    bool camera()const{return av_find_best_stream(input,AVMEDIA_TYPE_AUDIO,-1,-1,nullptr,0)>=0;}
    void verify(double seconds,bool expectCamera,int expectedRotation)const{
        if(rotation!=expectedRotation)throw std::runtime_error("Video display orientation changed during stream copy");
        unsigned audio=0;
        for(unsigned i=0;i<input->nb_streams;++i){
            const auto* stream=input->streams[i];
            if(stream->codecpar->codec_type==AVMEDIA_TYPE_AUDIO)++audio;
            const auto unit=av_q2d(stream->time_base);
            if(stream->start_time==AV_NOPTS_VALUE || std::abs(stream->start_time*unit)>.002 ||
               std::abs(stream->duration*unit-seconds)>.025)
                throw std::runtime_error("Stream copy cannot maintain these boundaries. Choose keyframe cuts.");
        }
        if(audio!=(expectCamera?2u:1u))throw std::runtime_error("Unexpected audio stream count");
    }
    double key(double seconds){
        const auto pts=origin+std::llround(seconds/av_q2d(base));
        const auto* entry=avformat_index_get_entry_from_timestamp(input->streams[index],pts,AVSEEK_FLAG_BACKWARD);
        check(entry && (entry->flags&AVINDEX_KEYFRAME));
        check(av_seek_frame(input,index,entry->timestamp,AVSEEK_FLAG_BACKWARD)>=0);
        while(av_read_frame(input,packet)>=0){
            const auto time=packet->pts;
            const bool found=packet->stream_index==index && (packet->flags&AV_PKT_FLAG_KEY);
            av_packet_unref(packet);
            if(found && time!=AV_NOPTS_VALUE)return (time-origin)*av_q2d(base);
        }
        throw std::runtime_error("No usable keyframe");
    }
    juce::Image read(double seconds,int limit){
        const auto target=origin+std::llround(seconds/av_q2d(base));
        if(last==AV_NOPTS_VALUE || target<last || (target-last)*av_q2d(base)>0.6){
            check(av_seek_frame(input,index,target,AVSEEK_FLAG_BACKWARD)>=0);
            avcodec_flush_buffers(decoder);
            last=AV_NOPTS_VALUE;
        }
        while(last==AV_NOPTS_VALUE || last+std::max<int64_t>(1,frame->duration)<=target){
            int r=avcodec_receive_frame(decoder,frame);
            if(r==AVERROR(EAGAIN)){
                do {
                    av_packet_unref(packet);
                    r=av_read_frame(input,packet);
                }while(r>=0 && packet->stream_index!=index);
                check(avcodec_send_packet(decoder,r<0?nullptr:packet)>=0);
                av_packet_unref(packet);
                continue;
            }
            check(r>=0 && frame->best_effort_timestamp!=AV_NOPTS_VALUE);
            last=frame->best_effort_timestamp;
        }
        check(frame->width>0 && frame->height>0);
        const int w=std::min(limit,frame->width),h=std::max(1,w*frame->height/frame->width);
        check(w>0 && h<=4096);
        juce::Image image(juce::Image::ARGB,w,h,false,juce::SoftwareImageType{});
        {
        juce::Image::BitmapData pixels(image,juce::Image::BitmapData::writeOnly);
        scaler=sws_getCachedContext(scaler,frame->width,frame->height,static_cast<AVPixelFormat>(frame->format),
            w,h,AV_PIX_FMT_BGRA,SWS_BILINEAR,nullptr,nullptr,nullptr);
        uint8_t* dst[]{pixels.data,nullptr,nullptr,nullptr};
        int stride[]{pixels.lineStride,0,0,0};
        check(scaler && sws_scale(scaler,frame->data,frame->linesize,0,frame->height,dst,stride)==h);
        }
        if(!rotation)return image;
        juce::Image rotated(juce::Image::ARGB,rotation%2?h:w,rotation%2?w:h,false,juce::SoftwareImageType{});
        {
            juce::Image::BitmapData src(image,juce::Image::BitmapData::readOnly);
            juce::Image::BitmapData dst(rotated,juce::Image::BitmapData::writeOnly);
            for(int y=0;y<h;++y)for(int x=0;x<w;++x){
                const int dx=rotation==1?y:rotation==2?w-1-x:h-1-y;
                const int dy=rotation==1?w-1-x:rotation==2?h-1-y:x;
                std::memcpy(dst.getPixelPointer(dx,dy),src.getPixelPointer(x,y),sizeof(juce::PixelARGB));
            }
        }
        return rotated;
    }
};
class VideoWindow final : public juce::DocumentWindow {
public:
    juce::ImageComponent screen;
    VideoWindow():DocumentWindow("Video",juce::Colours::black,closeButton){
        screen.setImagePlacement(juce::RectanglePlacement::centred);
        setContentNonOwned(&screen,false);
        setResizable(true,true);
        setAlwaysOnTop(true);
        setWantsKeyboardFocus(false);
        setMouseClickGrabsKeyboardFocus(false);
        screen.setWantsKeyboardFocus(false);
        centreWithSize(800,480);
    }
    ~VideoWindow() override{clearContentComponent();}
    void closeButtonPressed() override{setVisible(false);}
};

juce::MouseCursor noteTrimCursor(bool right);
class VideoLane final : public juce::Component, private juce::Timer {
    using Sample=mrs::Sample;
    using Region=mrs::VideoRegion;
    Desktop& d;
    Arrangement& a;
    juce::TextButton sound{"Cam"};
    kit::MRButton mute{"M"},solo{"S"};
    std::set<int> selection;
    int pivot{-1};
    bool singleOnClick{};
    std::vector<Region> moved;
    std::set<Sample> restoreSelection;
    struct CameraPipe {
        juce::ChildProcess child;
        bool started{};
        ~CameraPipe(){if(started && child.isRunning())child.kill();}
        void pull(const juce::StringArray& args,std::span<float> output,std::stop_token stop){
            if(!started){
                started=child.start(args,juce::ChildProcess::wantStdOut);
                if(!started)throw std::runtime_error("Cannot start camera audio");
            }
            auto remaining=std::as_writable_bytes(output);
            while(!remaining.empty()&&!stop.stop_requested()){
                const int got=child.readProcessOutput(remaining.data(),int(remaining.size()));
                if(got<=0)break;
                remaining=remaining.subspan(size_t(got));
            }
            std::fill(remaining.begin(),remaining.end(),std::byte{});
        }
    };
    // One peak per millisecond of source time. Edits only change the viewport.
    using Peaks=std::vector<float>;
    std::map<std::string,std::shared_ptr<Peaks>> waves;
    juce::ThreadPool analysis{1};
    std::stop_source waveStop;
    const void* projectStore{};
    int sourceRate{};
    static juce::String ffmpeg(){
        return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("ffmpeg.exe").getFullPathName();
    }
    void requestWave(const Region& c){
        if(c.camera_detached || waves.contains(c.source))return;
        waves.emplace(c.source,nullptr);
        analysis.addJob([safe=juce::Component::SafePointer<VideoLane>(this),file=c.source,stop=waveStop.get_token()]{
            if(stop.stop_requested())return;
            auto peaks=std::make_shared<Peaks>();
            try{
                VideoReader source;
                source.readPeaks(file,*peaks,stop);
            }catch(...){}
            if(!stop.stop_requested())juce::MessageManager::callAsync([safe,file,peaks,stop]{
                if(safe && !stop.stop_requested() && safe->waves.contains(file)){
                    safe->waves[file]=peaks;safe->repaint();
                }
            });
        });
    }
    void paintWave(juce::Graphics& g,const Region& c,juce::Rectangle<int> box){
        const auto it=waves.find(c.source);
        if(it==waves.end() || !it->second || it->second->empty())return;
        const auto& peaks=*it->second;
        const int right=std::min(getWidth(),box.getRight());
        const float mid=62.f+waveHeight*.5f;
        g.setColour(juce::Colour(0xff203948));g.fillRect(box.getX(),62,box.getWidth(),waveHeight-3);
        g.setColour(juce::Colour(0xff8ad9ef));
        auto bin=[&](int x){
            return size_t(std::clamp<Sample>(c.offset+at(x)-c.start,c.offset,c.offset+c.length-1)*1000/rate());
        };
        for(int x=std::max(a.left,box.getX());x<right;++x){
            const auto first=bin(x);
            if(first>=peaks.size())break;
            const auto last=std::min(peaks.size(),std::max(first+1,bin(x+1)));
            const float h=std::max(.5f,(waveHeight*.5f-4)* *std::max_element(peaks.begin()+first,peaks.begin()+last));
            g.drawVerticalLine(x,mid-h,mid+h);
        }
    }
    std::weak_ptr<mrs::audio::AudioEngine> monitorEngine;
    uint64_t monitorToken{};
    int monitorIndex{-1},monitorLast{-1};
    struct Segment {juce::StringArray args;Sample frames;};
    // Called only by the preview producer. Keep the next pipe primed while
    // the current one is draining, including boundaries inside a single block.
    struct CameraSequence {
        std::vector<Segment> parts;
        size_t current{};
        std::unique_ptr<CameraPipe> pipe,next;
        void pull(std::span<float> out,std::stop_token stop){
            while(!out.empty() && current<parts.size() && !stop.stop_requested()){
                auto& part=parts[current];
                if(!pipe)pipe=std::make_unique<CameraPipe>();
                const auto n=std::min<Sample>(part.frames,Sample(out.size()/2));
                pipe->pull(part.args,out.first(size_t(2*n)),stop);
                out=out.subspan(size_t(2*n));part.frames-=n;
                if(!next && current+1<parts.size() && part.frames<48000 && !stop.stop_requested()){
                    next=std::make_unique<CameraPipe>();
                    next->pull(parts[current+1].args,{},stop);
                }
                if(!part.frames){++current;pipe=std::move(next);}
            }
            std::fill(out.begin(),out.end(),0.f);
        }
    };
    Sample monitorTime{};
    double monitorClock{};
    void stopCamera(){
        if(auto engine=monitorEngine.lock();engine && monitorToken)engine->stop_editor_preview(monitorToken);
        monitorToken=0;monitorIndex=-1;
    }
    void monitor(int index,Sample now){
        if(index<0 || seen[index].camera_detached || !sound.getToggleState() || mute.getToggleState() || d.displayState().playback!=mrs::PlaybackState::playing ||
           d.app.recording() || d.app.export_active()){
            if(monitorToken)stopCamera();
            return;
        }
        const auto clock=juce::Time::getMillisecondCounterHiRes();
        const auto change=now-monitorTime;
        const bool seek=change<0 || std::abs(change-(clock-monitorClock)*rate()/1000.)>rate()*.06;
        monitorTime=now;monitorClock=clock;
        if(!seek && monitorIndex>=0 && index>=monitorIndex && index<=monitorLast && monitorEngine.lock()==d.app.engine())return;
        stopCamera();
        auto engine=d.app.engine();
        auto sequence=std::make_shared<CameraSequence>();
        mrs::audio::PreviewRange range;
        range.end=0;
        for(int j=index;j<int(seen.size());++j){
            const auto& c=seen[j];
            if(c.camera_detached || (j!=index && c.start!=seen[j-1].start+seen[j-1].length))break;
            const auto path=juce::String::fromUTF8(c.source.c_str());
            if(!juce::File::isAbsolutePath(path))break;
            const auto skip=j==index?now-c.start:0;
            const auto frames=c.length-skip;
            if(j>index && seen[j-1].source==c.source && seen[j-1].offset+seen[j-1].length==c.offset){
                sequence->parts.back().frames+=frames;
                range.end+=frames;monitorLast=j;continue;
            }
            sequence->parts.push_back({{ffmpeg(),"-v","quiet","-nostdin","-ss",
                juce::String(double(skip+c.offset)/rate(),9),"-f","mov","-i",path,
                "-map","0:a:0","-ac","2","-ar",juce::String(rate()),"-f","f32le","pipe:1"},frames});
            range.end+=frames;
            monitorLast=j;
        }
        if(!range.end)return;
        range.camera_solo=solo.getToggleState();
        range.camera_audio=[sequence](std::span<float> output,std::stop_token stop){
            sequence->pull(output,stop);
        };
        try{
            monitorToken=engine->play_editor_preview(std::move(range));
            monitorIndex=index;monitorEngine=engine;
        }catch(...){sound.setToggleState(false,juce::dontSendNotification);}
    }
    juce::TextButton add{"+"},player{"Player"},back{"<"},forward{">"};
    std::unique_ptr<VideoWindow> window;
    void step(int direction){
        const auto now=Sample(d.visualSample());
        const auto clips=d.project()->video;
        int i=find(clips,direction<0?std::max<Sample>(0,now-1):now);
        if(i<0)return;
        const auto& c=clips[i];
        const double frame=rate()/c.fps;
        const auto n=std::floor((now-c.start+c.offset+0.5)/frame);
        d.run([&]{d.app.seek(std::max<Sample>(0,c.start-c.offset+std::llround((n+direction)*frame)));});
    }
    std::unique_ptr<juce::FileChooser> chooser;
    std::unique_ptr<VideoReader> reader,thumbnailReader;
    std::string thumbnailSource;
    unsigned generation{};
    struct Tile {int x,width; Sample source;std::string id;};
    std::vector<Tile> tiles(const Region& c)const{
        std::vector<Tile> result;
        const int begin=px(c.start),end=std::min(getWidth(),px(c.start+c.length));
        const int first=std::max(0,(a.left-begin)/96);
        for(int x=begin+96*first;x<end;x+=96){
            const auto time=c.offset+std::clamp<Sample>(at(x)-c.start,0,c.length-1);
            result.push_back({x,std::min(96,px(c.start+c.length)-x),time,c.source+":"+std::to_string(time)});
        }
        return result;
    }
    std::string opened;
    struct Prepared {
        int index{};
        std::unique_ptr<VideoReader> decoder;
        juce::Image first;
        std::atomic<bool> ready{},cancelled{};
    };
    std::shared_ptr<Prepared> warm;
    juce::ThreadPool prefetch{1};
    Sample lastPosition{};
    double lastClock{};
    bool wasPlaying{};
    void discardWarm(){
        if(warm){
            warm->cancelled.store(true);
            prefetch.addJob([retired=std::move(warm)]{(void)retired;});
        }
    }
    void anticipate(int i,Sample now,bool playing){
        const auto clock=juce::Time::getMillisecondCounterHiRes();
        if(playing!=wasPlaying || now<lastPosition ||
            std::abs(double(now-lastPosition)-(playing?(clock-lastClock)*rate()/1000.:0.))>rate()*.06){
            discardWarm();++generation;previous.clear();
        }
        wasPlaying=playing;lastPosition=now;lastClock=clock;
        if(!playing || !window || !window->isVisible() || i<0){discardWarm();return;}
        if(warm && warm->index==i)return;
        if(warm && warm->index!=i+1)discardWarm();
        if(warm || i+1>=int(seen.size()) || seen[i+1].start-now>2*rate())return;
        if(seen[i+1].source==seen[i].source && seen[i].offset+seen[i].length==seen[i+1].offset)return;
        const auto& c=seen[i+1];
        warm=std::make_shared<Prepared>();warm->index=i+1;
        prefetch.addJob([slot=warm,file=c.source,t=double(c.offset)/rate()]{
            if(slot->cancelled.load())return;
            try{
                slot->decoder=std::make_unique<VideoReader>();
                slot->decoder->open(file);
                slot->first=slot->decoder->read(t,1280);
                slot->ready.store(true);
            }catch(...){}
        });
    }
    juce::ThreadPool pool{1};
    std::map<std::string,juce::Image> thumbs;
    std::vector<Region> seen;
    std::optional<Region> drag;
    int edge{}, selected{-1}, waveHeight{48}, resizeStart{};
    std::optional<Sample> guide;
    int edgeAt(const Region& c,int x)const{
        const int l=std::abs(x-px(c.start)),r=std::abs(x-px(c.start+c.length));
        return std::min(l,r)<6?(l<r?-1:1):0;
    }
    Sample snapped(Sample raw,Sample width=0)const{
        raw=std::max<Sample>(0,raw);
        auto result=a.snapSample(raw);
        Sample best=std::numeric_limits<Sample>::max();
        const auto p=d.project();
        for(int i=0;i<int(p->video.size());++i)if(i!=selected){
            const auto& c=p->video[i];
            for(auto target:{c.start+c.length,c.start-width}){
                const auto dist=std::abs(raw-target);
                if(target>=0 && dist<=best && dist*a.pixelsPerSecond<=6*rate()){
                    result=target;best=dist;
                }
            }
        }
        return result;
    }
    bool busy{}, pending{};
    std::string previous;
    double zoom{}, scroll{};
    int rate()const{return static_cast<int>(d.project()->sample_rate);}
    Sample at(int x)const{return std::max<Sample>(0,std::llround((x-a.left+a.horizontal)*rate()/a.pixelsPerSecond));}
    int px(Sample t)const{return a.left+juce::roundToInt(t*a.pixelsPerSecond/rate()-a.horizontal);}
    static int find(const std::vector<Region>& clips,Sample t){
        for(int i=0;i<int(clips.size());++i)if(t>=clips[i].start && t<clips[i].start+clips[i].length)return i;
        return -1;
    }
    void show(){
        if(!window)window=std::make_unique<VideoWindow>();
        window->setVisible(true);window->toFront(false);previous.clear();
    }
    void commit(std::vector<Region> clips){
        d.run([&]{d.app.set_video(std::move(clips));});
        a.resized();a.repaint();
    }
    void timerCallback() override{
        const auto p=d.project();
        const auto store=d.app.services().projects.get();
        const bool changed=store!=projectStore || sourceRate!=rate();
        if(changed){
            projectStore=store;sourceRate=rate();
            waveStop.request_stop();waveStop=std::stop_source{};waves.clear();
        }
        if(changed || seen!=p->video){
            stopCamera();discardWarm();++generation;thumbs.clear();drag.reset();selected=-1;
            pool.addJob([this]{reader.reset();thumbnailReader.reset();});
            seen=p->video;
            selection.clear();moved.clear();pivot=-1;
            if(!changed)for(int j=0;j<int(seen.size());++j)
                if(restoreSelection.contains(seen[j].start))selection.insert(j);
            restoreSelection.clear();
            std::erase_if(waves,[&](const auto& entry){
                return std::none_of(seen.begin(),seen.end(),[&](const auto& c){return c.source==entry.first;});
            });
            if(seen.empty()){waveStop.request_stop();waveStop=std::stop_source{};}
            for(const auto& clip:seen)requestWave(clip);
            zoom=a.pixelsPerSecond;scroll=a.horizontal;
            previous.clear();a.resized();repaint();
        }
        if(zoom!=a.pixelsPerSecond || scroll!=a.horizontal){if(thumbs.size()>128 || zoom!=a.pixelsPerSecond)thumbs.clear();zoom=a.pixelsPerSecond;scroll=a.horizontal;repaint();}
        if(seen.empty() && window){window->setVisible(false);window->screen.setImage({});}
        if((!isShowing() && (!window || !window->isVisible())) || seen.empty()){discardWarm();stopCamera();return;}
        const auto now=Sample(d.visualSample());
        int i=find(seen,now);
        anticipate(i,now,d.displayState().playback==mrs::PlaybackState::playing);
        monitor(i,now);
        if(busy || pending)return;
        bool preview=window && window->isVisible() && i>=0;
        if(!preview && window){window->screen.setImage({});previous.clear();}
        std::string id,file;
        double t{};
        if(preview){
            const auto& c=seen[i];
            t=double(now-c.start+c.offset)/rate();
            file=c.source;
            id=file+"@"+std::to_string(std::llround(std::floor(t*c.fps)));
            preview=id!=previous;
        }
        if(!preview){
            if(d.displayState().playback==mrs::PlaybackState::playing)return;
            id.clear();
            for(const auto& clip:seen){
                for(const auto& tile:tiles(clip)){
                    if(thumbs.contains(tile.id))continue;
                    file=clip.source;t=double(tile.source)/rate();id=tile.id;break;
                }
                if(!id.empty())break;
            }
            if(id.empty() || thumbs.size()>=256)return;
        }
        busy=true;
        const juce::Component::SafePointer<VideoLane> safe(this);
        std::shared_ptr<Prepared> prepared;
        if(preview && warm && warm->index==i){
            if(warm->ready.load()){
                prepared=warm;
                if(now-seen[i].start<rate()/seen[i].fps){
                    window->screen.setImage(warm->first);previous=id;
                }
            }
            discardWarm();
        }
        pool.addJob([this,safe,file,t,id,preview,prepared,epoch=generation]{
            juce::Image image;
            auto& stream=preview?reader:thumbnailReader;
            auto& source=preview?opened:thumbnailSource;
            try{
                if(prepared){stream=std::move(prepared->decoder);source=file;}
                if(!stream || source!=file){
                    stream=std::make_unique<VideoReader>();stream->open(file);source=file;
                }
                image=stream->read(t,preview?1280:128);
            }catch(...){stream.reset();}
            juce::MessageManager::callAsync([safe,id,image,preview,epoch]{
                if(!safe)return;
                safe->busy=false;
                if(epoch!=safe->generation)return;
                if(preview && safe->window){safe->window->screen.setImage(image);safe->previous=id;}
                else {safe->thumbs[id]=image;safe->repaint();}
            });
        });
    }
    void choose(int replace){
        chooser=std::make_unique<juce::FileChooser>(replace<0?"Import video":"Relink video",juce::File{},"*.mov;*.mp4");
        chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
            [safe=juce::Component::SafePointer<VideoLane>(this),replace](const auto& fc){
                if(safe && fc.getResult()!=juce::File{})safe->load(fc.getResult(),Sample(safe->d.visualSample()),replace);
            });
    }
    friend void videoSmoke(std::function<void(juce::String)>);
    void exportVideo(juce::File destination={},bool includeCamera=false);
    void extractAudio(int index){
        const auto project=d.project();
        if(index<0||index>=int(project->video.size())||project->video[index].camera_detached)return;
        const auto region=project->video[index];
        const int sr=rate();
        const auto source=juce::File(juce::String::fromUTF8(region.source.c_str()));
        const auto tool=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("ffmpeg.exe");
        d.run([&]{
            if(!source.existsAsFile()||!tool.existsAsFile())throw std::runtime_error("Missing video source or FFmpeg runtime");
            d.app.queue_wav_import({std::filesystem::path(source.getFullPathName().toWideCharPointer())},{},region.start,
                [tool,sr,region](const auto& input,const auto& output,std::stop_token stop){
                    const auto path=juce::String(input.wstring().c_str());
                    VideoReader probe;probe.open(path.toStdString());
                    if(!probe.camera())throw std::runtime_error("Video has no camera audio");
                    const double duration=double(region.source_length)/sr;
                    const auto filter="asetpts=PTS-("+juce::String(probe.originSeconds(),9)+")/TB,aresample=async=1:first_pts=0,apad";
                    juce::StringArray args{tool.getFullPathName(),"-v","error","-nostdin","-n","-copyts","-i",path,
                        "-map","0:a:0","-af",filter,"-t",juce::String(duration,9),"-ar",juce::String(sr),
                        "-c:a","pcm_s24le",juce::String(output.wstring().c_str())};
                    juce::ChildProcess child;
                    if(!child.start(args))throw std::runtime_error("Cannot launch camera decoder");
                    while(!child.waitForProcessToFinish(50)){
                        if(stop.stop_requested()){
                            child.kill();child.waitForProcessToFinish(1000);
                            throw std::runtime_error("Camera audio import cancelled");
                        }
                    }
                    if(child.getExitCode()!=0)throw std::runtime_error("Cannot decode camera audio");
                },region);
        });
    }
public:
    void showExport(){exportVideo();}
    VideoLane(Desktop& desktop,Arrangement& arrangement):d(desktop),a(arrangement){
        sound.setClickingTogglesState(true);sound.setToggleState(true,juce::dontSendNotification);
        sound.setTooltip("Monitor source camera audio (excluded from master mix). Extract audio to edit and mix it.");
        for(auto* b:{&sound,&add,&player,&back,&forward})addAndMakeVisible(*b);
        for(auto* b:{&mute,&solo}){addAndMakeVisible(*b);b->setClickingTogglesState(true);}
        mute.setTitle("Mute camera");mute.setTooltip("Mute camera audio");
        solo.setTitle("Solo camera");solo.setTooltip("Monitor only camera audio");
        mute.onClick=[this]{
            if(mute.getToggleState())solo.setToggleState(false,juce::dontSendNotification);
            stopCamera();
        };
        solo.onClick=[this]{
            if(solo.getToggleState()){
                mute.setToggleState(false,juce::dontSendNotification);
                sound.setToggleState(true,juce::dontSendNotification);
            }
            stopCamera();
        };
        sound.onClick=[this]{
            mute.setToggleState(false,juce::dontSendNotification);
            if(!sound.getToggleState())solo.setToggleState(false,juce::dontSendNotification);
            stopCamera();
        };
        add.setTooltip("Import MP4 or MOV");add.onClick=[this]{choose(-1);};
        player.onClick=[this]{show();};
        back.setTooltip("Previous frame");back.onClick=[this]{step(-1);};
        forward.setTooltip("Next frame");forward.onClick=[this]{step(1);};
        startTimerHz(60);
    }
    int laneHeight()const{return 62+waveHeight;}
    void resized() override{
        mute.setBounds(10,33,28,23);solo.setBounds(42,33,28,23);
        player.setBounds(78,5,72,23);
        sound.setBounds(154,5,82,23);
        back.setBounds(78,33,34,23);forward.setBounds(116,33,34,23);add.setBounds(208,33,28,23);
    }
    ~VideoLane() override{stopTimer();waveStop.request_stop();stopCamera();pool.removeAllJobs(true,-1);}
    void load(juce::File file,Sample start,int replace=-1){
        if(pending)return;
        pending=true;
        auto p=d.project();
        auto path=file.getFullPathName().toStdString();
        pool.addJob([safe=juce::Component::SafePointer<VideoLane>(this),p,path,start,replace]{
            VideoReader probe;
            bool ok=false;
            try{probe.open(path);probe.read(0,128);ok=true;}catch(...){}
            juce::MessageManager::callAsync([safe,p,path,start,replace,ok,fps=probe.fps,len=Sample(std::llround(probe.duration*p->sample_rate))]{
                if(!safe)return;
                safe->pending=false;
                if(p!=safe->d.project())return;
                auto clips=p->video;
                if(!ok){safe->d.message="Cannot read video";return;}
                if(replace>=0){
                    if(replace>=int(clips.size()))return;
                    const auto old=clips[replace].source;
                    for(auto& c:clips)if(c.source==old){
                        if(c.offset+c.length>len){safe->d.message="Replacement video too short";return;}
                        c.source=path;c.source_length=len;c.fps=fps;
                    }
                }else clips.push_back({path,start,0,len,len,fps});
                safe->thumbs.clear();safe->commit(std::move(clips));safe->show();
            });
        });
    }
    void importVideo(){choose(-1);}
    void drop(const juce::String& f,int x){load(juce::File(f),at(x));}
    void paint(juce::Graphics& g) override{
        g.fillAll(juce::Colour(0xff171e27));
        g.setColour(juce::Colours::white);
        g.drawText("Video",12,5,62,23,juce::Justification::centredLeft);
        g.reduceClipRegion(a.left,0,getWidth(),getHeight());
        int i=0;
        for(auto c:d.project()->video){
            const bool marked=selection.contains(i);
            if(!moved.empty() && i<int(moved.size()))c=moved[i];
            else if(i==selected && drag)c=*drag;
            ++i;
            auto box=juce::Rectangle<int>(px(c.start),2,std::max(2,px(c.start+c.length)-px(c.start)),58);
            g.setColour(juce::Colour(0xff31536b));g.fillRoundedRectangle(box.toFloat(),4);
            bool missing=false;
            for(const auto& tile:tiles(c)){
                auto img=thumbs.find(tile.id);
                if(img==thumbs.end())continue;
                if(!img->second.isValid()){missing=true;break;}
                if(tile.width>3)g.drawImageWithin(img->second,tile.x+1,3,tile.width-2,56,juce::RectanglePlacement::centred);
            }
            if(!c.camera_detached)paintWave(g,c,box);
            if(marked){
                g.setColour(juce::Colour(0xff8ad9ef));
                g.drawRect(box.withBottom(getHeight()-3),2);
            }
            auto label=box.withLeft(std::max(a.left,box.getX())).removeFromBottom(19);
            if(label.getWidth()<=0)continue;
            g.setColour(juce::Colours::black.withAlpha(.7f));g.fillRect(label);
            g.setColour(missing?juce::Colours::salmon:juce::Colours::white);
            g.drawText(missing?"Missing video - Relink":juce::File(juce::String::fromUTF8(c.source.c_str())).getFileName(),
                       label.reduced(3,0),juce::Justification::centredLeft);
        }
        g.setColour(juce::Colours::white.withAlpha(.35f));
        g.drawHorizontalLine(getHeight()-2,float(a.left),float(getWidth()));
        if(guide){g.setColour(juce::Colours::orange);g.drawVerticalLine(px(*guide),0,float(getHeight()));}
    }
    void mouseMove(const juce::MouseEvent& e) override{
        const auto p=d.project();
        int i=e.x>=a.left?find(p->video,at(e.x)):-1;
        if(i<0 && e.x>a.left)i=find(p->video,at(e.x-1));
        int side=i>=0?edgeAt(p->video[i],e.x):0;
        if(e.y>=getHeight()-5)setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
        else if(d.knifeMode)setMouseCursor(juce::MouseCursor::CrosshairCursor);
        else if(side)setMouseCursor(noteTrimCursor(side>0));
        else setMouseCursor(juce::MouseCursor::NormalCursor);
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override{
        if(!d.knifeMode && e.x>=a.left && e.y<getHeight()-5){d.run([&]{d.app.seek(at(e.x));});show();}
    }
    void mouseDown(const juce::MouseEvent& e) override{
        auto clips=d.project()->video;
        if(e.x<a.left && !e.mods.isPopupMenu()){
            return;
        }
        if(!e.mods.isPopupMenu() && e.y>=getHeight()-5){resizeStart=waveHeight;return;}
        if(clips!=seen)timerCallback();
        selected=find(clips,at(e.x));
        if(!d.knifeMode && selected<0 && !e.mods.isPopupMenu())
            selected=find(clips,at(e.x-1));
        if(e.mods.isPopupMenu()){
            juce::PopupMenu menu;
            menu.addItem(1,"Import video...");
            menu.addItem(2,"Show player");
            menu.addItem(3,"Split here",selected>=0);
            menu.addItem(4,"Relink...",selected>=0);
            menu.addItem(5,"Remove fragment",selected>=0);
            menu.addItem(6,"Previous frame",selected>=0);
            menu.addItem(7,"Next frame",selected>=0);
            menu.addItem(8,"Extract audio to track",selected>=0&&!clips[selected].camera_detached);
            menu.showMenuAsync(studioPopupOptions(this,e.getScreenPosition()),[safe=juce::Component::SafePointer<VideoLane>(this),clips,index=selected,t=at(e.x)](int n)mutable{
                if(!safe || !n || clips!=safe->d.project()->video)return;
                if(n==1)return safe->choose(-1);
                if(n==2)return safe->show();
                if(n==8)return safe->extractAudio(index);
                if(index<0)return;
                auto& c=clips[index];
                if(n==4)return safe->choose(index);
                if(n>=6){
                    safe->step(n==6?-1:1);
                    return;
                }
                if(n==3 && t>c.start){
                    auto right=c;right.offset+=t-c.start;right.length-=t-c.start;right.start=t;c.length=t-c.start;
                    clips.push_back(right);
                }else if(n==5)clips.erase(clips.begin()+index);
                safe->commit(std::move(clips));
            });
        }else if(selected>=0){
            if(d.knifeMode){
                auto& c=clips[selected];
                const auto t=a.sampleAt(e.position.x,!e.mods.isShiftDown());
                if(t<=c.start || t>=c.start+c.length)return;
                auto right=c;right.offset+=t-c.start;right.length-=t-c.start;right.start=t;c.length=t-c.start;
                clips.push_back(right);commit(std::move(clips));return;
            }
            singleOnClick=!e.mods.isCtrlDown() && !e.mods.isShiftDown();
            if(e.mods.isCtrlDown()){
                if(selection.erase(selected)){pivot=-1;repaint();return;}
                selection.insert(selected);pivot=selected;
            }else if(e.mods.isShiftDown() && pivot>=0){
                for(int j=std::min(pivot,selected);j<=std::max(pivot,selected);++j)selection.insert(j);
            }else{
                if(!selection.contains(selected))selection={selected};
                pivot=selected;
            }
            repaint();
            drag=clips[selected];
            edge=edgeAt(*drag,e.x);
        }else{selection.clear();pivot=-1;repaint();}
    }
    void mouseDrag(const juce::MouseEvent& e) override{
        if(resizeStart){
            waveHeight=std::clamp(resizeStart+e.getDistanceFromDragStartY(),18,std::max(18,std::min(400,a.getHeight()-160)));
            a.resized();a.repaint();return;
        }
        if(!drag || selected<0 || selected>=int(d.project()->video.size()))return;
        auto c=d.project()->video[selected];
        auto delta=Sample(std::llround(double(e.getDistanceFromDragStartX())*rate()/a.pixelsPerSecond));
        guide.reset();
        const auto anchor=c.start+(edge>0?c.length:0);
        const bool snap=d.snap && !e.mods.isShiftDown() && delta;
        if(snap && edge)delta=snapped(anchor+delta)-anchor;
        const auto& clips=d.project()->video;
        const Sample low=selected?clips[selected-1].start+clips[selected-1].length:0;
        const Sample high=selected+1<int(clips.size())?clips[selected+1].start:mrs::max_sample;
        if(edge<0){
            delta=std::clamp(delta,-std::min(c.offset,c.start-low),c.length-1);
            c.start+=delta;c.offset+=delta;c.length-=delta;
        }else if(edge>0)c.length=std::clamp<Sample>(c.length+delta,1,std::min(c.source_length-c.offset,high-c.start));
        else {
            Sample line{};
            if(snap)delta=a.snapMotion(c.start,delta,&selection,&line);
            Sample lower=-clips[*selection.begin()].start;
            Sample upper=mrs::max_sample-clips[*selection.rbegin()].start-clips[*selection.rbegin()].length;
            for(int j:selection){
                if(j && !selection.contains(j-1))
                    lower=std::max(lower,clips[j-1].start+clips[j-1].length-clips[j].start);
                if(j+1<int(clips.size()) && !selection.contains(j+1))
                    upper=std::min(upper,clips[j+1].start-clips[j].start-clips[j].length);
            }
            // Allow jumps over intervening clips when the whole selection fits.
            auto limited=std::clamp(delta,-clips[*selection.begin()].start,
                                    mrs::max_sample-clips[*selection.rbegin()].start-clips[*selection.rbegin()].length);
            const auto requested=limited;
            for(int j:selection){
                const auto begin=clips[j].start+limited;
                auto it=std::lower_bound(clips.begin(),clips.end(),begin,
                    [](const Region& item,Sample t){return item.start+item.length<=t;});
                for(;it!=clips.end() && it->start<begin+clips[j].length;++it)
                    if(!selection.contains(int(it-clips.begin()))){limited=std::clamp(delta,lower,upper);break;}
                if(limited!=requested)break;
            }
            moved=clips;
            for(int j:selection)moved[j].start+=limited;
            if(snap && limited==delta)guide=line;
            repaint();return;
        }
        if(snap)guide=edge>0?c.start+c.length:c.start;
        drag=c;repaint();
    }
    void mouseUp(const juce::MouseEvent&) override{
        auto clips=d.project()->video;
        resizeStart=0;guide.reset();repaint();
        if(drag && singleOnClick && moved.empty())selection={selected};
        if(!moved.empty()){
            if(clips==seen && moved!=clips){
                for(int j:selection)restoreSelection.insert(moved[j].start);
                commit(std::move(moved));
            }
            moved.clear();drag.reset();return;
        }
        if(drag && selected>=0 && selected<int(clips.size()) && clips[selected]!=*drag){clips[selected]=*drag;drag.reset();commit(std::move(clips));}
        drag.reset();
    }
};
#include "VideoExport.inc"
}
