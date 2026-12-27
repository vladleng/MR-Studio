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

class VideoLane final : public juce::Component, private juce::Timer {
    using Sample=mrs::Sample;
    using Region=mrs::VideoRegion;
    Desktop& d;
    Arrangement& a;
    juce::TextButton sound{"Cam"};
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
    std::weak_ptr<mrs::audio::AudioEngine> monitorEngine;
    uint64_t monitorToken{};
    int monitorIndex{-1};
    Sample monitorTime{};
    double monitorClock{};
    void stopCamera(){
        if(auto engine=monitorEngine.lock();engine && monitorToken)engine->stop_editor_preview(monitorToken);
        monitorToken=0;monitorIndex=-1;
    }
    void monitor(int index,Sample now){
        if(index<0 || seen[index].camera_detached || !sound.getToggleState() || d.displayState().playback!=mrs::PlaybackState::playing ||
           d.app.recording() || d.app.export_active()){
            if(monitorToken)stopCamera();
            return;
        }
        const auto clock=juce::Time::getMillisecondCounterHiRes();
        const auto change=now-monitorTime;
        const bool seek=change<0 || std::abs(change-(clock-monitorClock)*rate()/1000.)>rate()*.06;
        monitorTime=now;monitorClock=clock;
        if(!seek && monitorIndex==index && monitorEngine.lock()==d.app.engine())return;
        stopCamera();
        const auto& c=seen[index];
        auto engine=d.app.engine();
        auto tool=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("ffmpeg.exe");
        const auto path=juce::String::fromUTF8(c.source.c_str());
        if(!juce::File::isAbsolutePath(path))return;
        juce::StringArray args{tool.getFullPathName(),"-v","quiet","-nostdin","-ss",
            juce::String(double(now-c.start+c.offset)/rate(),9),"-f","mov","-i",path,
            "-map","0:a:0","-ac","2","-ar",juce::String(rate()),"-f","f32le","pipe:1"};
        mrs::audio::PreviewRange range;
        range.end=c.start+c.length-now;
        range.camera_audio=[pipe=std::make_shared<CameraPipe>(),args](std::span<float> output,std::stop_token stop){
            pipe->pull(args,output,stop);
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
    juce::ThreadPool pool{1};
    std::map<std::string,juce::Image> thumbs;
    std::vector<Region> seen;
    std::optional<Region> drag;
    int edge{}, selected{-1};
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
        if(seen!=p->video){
            stopCamera();++generation;thumbs.clear();drag.reset();selected=-1;
            pool.addJob([this]{reader.reset();thumbnailReader.reset();});
            seen=p->video;zoom=a.pixelsPerSecond;scroll=a.horizontal;
            previous.clear();a.resized();repaint();
        }
        if(zoom!=a.pixelsPerSecond || scroll!=a.horizontal){if(thumbs.size()>128 || zoom!=a.pixelsPerSecond)thumbs.clear();zoom=a.pixelsPerSecond;scroll=a.horizontal;repaint();}
        if(seen.empty() && window){window->setVisible(false);window->screen.setImage({});}
        if((!isShowing() && (!window || !window->isVisible())) || seen.empty()){stopCamera();return;}
        const auto now=Sample(d.visualSample());
        int i=find(seen,now);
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
        pool.addJob([this,safe,file,t,id,preview,epoch=generation]{
            juce::Image image;
            auto& stream=preview?reader:thumbnailReader;
            auto& source=preview?opened:thumbnailSource;
            try{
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
        add.setTooltip("Import MP4 or MOV");add.onClick=[this]{choose(-1);};
        player.onClick=[this]{show();};
        back.setTooltip("Previous frame");back.onClick=[this]{step(-1);};
        forward.setTooltip("Next frame");forward.onClick=[this]{step(1);};
        startTimerHz(60);
    }
    void resized() override{
        player.setBounds(78,5,72,23);
        sound.setBounds(154,5,82,23);
        back.setBounds(78,33,34,23);forward.setBounds(116,33,34,23);add.setBounds(208,33,28,23);
    }
    ~VideoLane() override{stopTimer();stopCamera();pool.removeAllJobs(true,-1);}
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
        g.drawText("Video",12,0,62,getHeight(),juce::Justification::centredLeft);
        g.reduceClipRegion(a.left,0,getWidth(),getHeight());
        int i=0;
        for(auto c:d.project()->video){
            if(i++==selected && drag)c=*drag;
            auto box=juce::Rectangle<int>(px(c.start),2,std::max(2,px(c.start+c.length)-px(c.start)),getHeight()-4);
            g.setColour(juce::Colour(0xff31536b));g.fillRoundedRectangle(box.toFloat(),4);
            bool missing=false;
            for(const auto& tile:tiles(c)){
                auto img=thumbs.find(tile.id);
                if(img==thumbs.end())continue;
                if(!img->second.isValid()){missing=true;break;}
                if(tile.width>3)g.drawImageWithin(img->second,tile.x+1,3,tile.width-2,getHeight()-6,juce::RectanglePlacement::centred);
            }
            auto label=box.withLeft(std::max(a.left,box.getX())).removeFromBottom(19);
            if(label.getWidth()<=0)continue;
            g.setColour(juce::Colours::black.withAlpha(.7f));g.fillRect(label);
            g.setColour(missing?juce::Colours::salmon:juce::Colours::white);
            g.drawText(missing?"Missing video - Relink":juce::File(juce::String::fromUTF8(c.source.c_str())).getFileName(),
                       label.reduced(3,0),juce::Justification::centredLeft);
        }
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override{
        if(e.x>=a.left){d.run([&]{d.app.seek(at(e.x));});show();}
    }
    void mouseDown(const juce::MouseEvent& e) override{
        auto clips=d.project()->video;
        if(e.x<a.left && !e.mods.isPopupMenu()){
            return;
        }
        selected=find(clips,at(e.x));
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
            drag=clips[selected];
            edge=e.x-px(drag->start)<6?-1:px(drag->start+drag->length)-e.x<6?1:0;
        }
    }
    void mouseDrag(const juce::MouseEvent& e) override{
        if(!drag || selected>=int(d.project()->video.size()))return;
        auto c=d.project()->video[selected];
        auto delta=Sample(std::llround(double(e.getDistanceFromDragStartX())*rate()/a.pixelsPerSecond));
        if(edge<0){
            delta=std::clamp(delta,-std::min(c.offset,c.start),c.length-1);
            c.start+=delta;c.offset+=delta;c.length-=delta;
        }else if(edge>0)c.length=std::clamp<Sample>(c.length+delta,1,c.source_length-c.offset);
        else c.start=std::max<Sample>(0,c.start+delta);
        drag=c;repaint();
    }
    void mouseUp(const juce::MouseEvent&) override{
        auto clips=d.project()->video;
        if(drag && selected<int(clips.size())){clips[selected]=*drag;drag.reset();commit(std::move(clips));}
        drag.reset();
    }
};
#include "VideoExport.inc"
}
