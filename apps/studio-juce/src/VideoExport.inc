// Included inside namespace ui. Probe once, then use the same frame-aligned
// interval for the shared master render and FFmpeg stream copy.
inline VideoCopy prepareVideoCopy(const mrs::Project& project,mrs::LoopRange requestedRange){
    using Region=mrs::VideoRegion;
    using Sample=mrs::Sample;
    auto first=requestedRange.start,last=requestedRange.end;
    const auto sr=project.sample_rate;
    int index=0;
    while(index<int(project.video.size()) && project.video[index].start+project.video[index].length<=first)++index;
    if(index==int(project.video.size()) || project.video[index].start>first)
        throw std::runtime_error("Set Start and End markers over video.");
    std::vector<Region> parts;
    for(int i=index;i<int(project.video.size());++i){
        const auto& c=project.video[i];
        if(c.start>=last)break;
        if(!parts.empty()){
            auto& prev=parts.back();
            if(prev.start+prev.length!=c.start)throw std::runtime_error("Stream copy cannot fill a video gap.");
            if(prev.source==c.source && prev.offset+prev.length==c.offset){prev.length+=c.length;continue;}
        }
        parts.push_back(c);
    }
    auto clip=parts.front();
    if(parts.back().start+parts.back().length<last)throw std::runtime_error("End is outside video.");
    std::string signature;
    juce::String list="ffconcat version 1.0\n";
    Sample key{};
    bool camera=false;
    int orientation=0;
    for(const auto& part:parts){
        VideoReader probe;
        probe.open(part.source);
        if(&part==&parts.front()){signature=probe.signature();camera=probe.camera();orientation=probe.quarterTurns();}
        else if(probe.signature()!=signature)throw std::runtime_error("Incompatible video or camera audio parameters for stream copy.");
        const auto requested=part.offset+std::max<Sample>(0,first-part.start);
        const auto in=std::llround(probe.key(double(requested)/sr)*sr);
        if(in<part.offset || in>=part.offset+part.length)
            throw std::runtime_error("Choose a Start marker with a keyframe inside the clip.");
        if(&part==&parts.front()){first=part.start+in-part.offset;key=in;}
        else if(in!=part.offset)throw std::runtime_error("Move the internal cut to a keyframe for stream copy.");
        if(&part==&parts.back()){
            const auto endTime=std::round(double(part.offset+last-part.start)*part.fps/sr)/part.fps;
            last=std::min<Sample>(part.start+part.length,part.start+std::llround(endTime*sr)-part.offset);
        }
        const auto out=part.offset+std::min(last-part.start,part.length);
        if(out<=in)throw std::runtime_error("Empty frame range");
        auto path=juce::String::fromUTF8(part.source.c_str()).replaceCharacter('\\','/');
        if(path.containsAnyOf("\r\n"))throw std::runtime_error("Unsupported source path");
        list+="file '"+path.replace("'","'\\''")+"'\ninpoint "+juce::String(double(in)/sr,9)
            +"\noutpoint "+juce::String(double(out)/sr,9)+"\nduration "+juce::String(double(out-in)/sr,9)+"\n";
    }
    const auto range=juce::String(double(first)/sr,6)+" - "+juce::String(double(last)/sr,6)+" s";
    return {{first,last},range,camera,
        [first,last,key,clip,list,orientation,sr=double(sr),multiple=parts.size()>1]
        (juce::File out,juce::File mix,bool writeCamera,std::stop_token stop){
        const auto tool=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("ffmpeg.exe");
        if(!tool.existsAsFile())throw std::runtime_error("Missing FFmpeg runtime");
        juce::TemporaryFile result(out);
        juce::TemporaryFile manifest(".ffconcat");
        juce::StringArray args{tool.getFullPathName(),"-nostdin","-v","error","-n"};
        if(multiple){
            if(!manifest.getFile().replaceWithText(list,false,false,"\n"))
                throw std::runtime_error("Cannot prepare video edits");
            args.addArray(juce::StringArray{"-copyts","-f","concat","-safe","0","-auto_convert","0","-i",manifest.getFile().getFullPathName()});
        }else args.addArray(juce::StringArray{"-ss",juce::String(key/sr,9),"-i",juce::String::fromUTF8(clip.source.c_str())});
        args.addArray(juce::StringArray{"-i",mix.getFullPathName(),
            "-t",juce::String((last-first)/sr,9),"-map","0:v:0","-map","1:a:0",
            "-c:v","copy","-c:a",out.hasFileExtension("mov")?"pcm_s24le":"aac","-ar","48000",
            "-metadata:s:a:0","handler_name=MR Studio Mix","-disposition:a:0","default"});
        if(writeCamera){
            args.addArray(juce::StringArray{"-map","0:a:0?","-metadata:s:a:1","handler_name=Camera","-disposition:a:1","0"});
            if(multiple)args.addArray(juce::StringArray{"-filter:a:1","aresample=async=1:first_pts=0"});
        }
        args.add(result.getFile().getFullPathName());
        if(stop.stop_requested())return false;
        juce::ChildProcess process;
        if(!process.start(args,0))throw std::runtime_error("Cannot launch FFmpeg");
        while(!process.waitForProcessToFinish(50)){
            if(stop.stop_requested()){
                process.kill();process.waitForProcessToFinish(2000);return false;
            }
        }
        if(stop.stop_requested())return false;
        if(process.getExitCode()!=0 || result.getFile().getSize()==0)
            throw std::runtime_error("Video stream copy failed. Check source and output format.");
        {
            VideoReader verify;
            verify.open(result.getFile().getFullPathName().toStdString());
            verify.verify((last-first)/sr,writeCamera,orientation);
        }
        if(stop.stop_requested())return false;
        if(out.exists() || !result.getFile().moveFileTo(out))throw std::runtime_error("Cannot save video file");
        return true;
    }};
}
