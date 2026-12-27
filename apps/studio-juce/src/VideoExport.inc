// Included inside namespace ui. The master render uses the same range as the remux.
inline void VideoLane::exportVideo(juce::File destination,bool includeCamera){
    if(d.app.recording() || d.app.export_active() || d.app.engine()->state().playback==mrs::PlaybackState::playing){
        d.message="Stop playback before video export";return;
    }
    const auto project=d.project();
    const mrs::Timeline timeline(project->time,project->sample_rate);
    Sample first=-1,last=-1;
    for(const auto& marker:project->markers){
        auto name=juce::String::fromUTF8(marker.name.c_str()).trim().toLowerCase();
        if(name!="start" && name!="end")continue;
        auto& value=name=="start"?first:last;
        if(value>=0){d.message="Duplicate Start or End marker";return;}
        value=timeline.to_samples(marker.tick);
    }
    const int index=find(project->video,first);
    if(first<0 || last<=first || index<0){d.message="Set Start and End markers over video";return;}
    try{
        std::vector<Region> parts;
        for(int i=index;i<int(project->video.size());++i){
            const auto& c=project->video[i];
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
            const auto in=std::llround(probe.key(double(requested)/rate())*rate());
            if(in<part.offset || in>=part.offset+part.length)
                throw std::runtime_error("Choose a Start marker with a keyframe inside the clip.");
            if(&part==&parts.front()){first=part.start+in-part.offset;key=in;}
            else if(in!=part.offset)throw std::runtime_error("Move the internal cut to a keyframe for stream copy.");
            if(&part==&parts.back()){
                const auto endTime=std::round(double(part.offset+last-part.start)*part.fps/rate())/part.fps;
                last=std::min<Sample>(part.start+part.length,part.start+std::llround(endTime*rate())-part.offset);
            }
            const auto out=part.offset+std::min(last-part.start,part.length);
            if(out<=in)throw std::runtime_error("Empty frame range");
            auto path=juce::String::fromUTF8(part.source.c_str()).replaceCharacter('\\','/');
            if(path.containsAnyOf("\r\n"))throw std::runtime_error("Unsupported source path");
            list+="file '"+path.replace("'","'\\''")+"'\ninpoint "+juce::String(double(in)/rate(),9)
                +"\noutpoint "+juce::String(double(out)/rate(),9)+"\nduration "+juce::String(double(out-in)/rate(),9)+"\n";
        }
        const auto range=juce::String(double(first)/rate(),6)+" - "+juce::String(double(last)/rate(),6)+" s";
        auto save=[safe=juce::Component::SafePointer<VideoLane>(this),project,first,last,key,clip,range,list,camera,orientation,multiple=parts.size()>1](juce::File out,bool withCamera){
            const bool writeCamera=camera&&withCamera;
            if(!safe || safe->d.project()!=project)return;
            if(out==juce::File{})return;
            safe->d.run([&]{
                if(out.exists() || !out.hasFileExtension("mov;mp4"))throw std::runtime_error("Choose a new .mov or .mp4 filename");
                const auto tool=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("ffmpeg.exe");
                if(!tool.existsAsFile())throw std::runtime_error("Missing FFmpeg runtime");
                juce::TemporaryFile mix(".wav");
                juce::TemporaryFile result(out.getFileExtension(),juce::TemporaryFile::useHiddenFile);
                const auto wav=std::filesystem::path(mix.getFile().getFullPathName().toWideCharPointer());
                if(!safe->d.app.export_wav(wav,first,last).completed)throw std::runtime_error("Master render failed");
                const double sr=project->sample_rate;
                juce::TemporaryFile manifest(".ffconcat");
                juce::StringArray args{tool.getFullPathName(),"-nostdin","-v","error","-n"};
                if(multiple){
                    if(!manifest.getFile().replaceWithText(list,false,false,"\n"))
                        throw std::runtime_error("Cannot prepare video edits");
                    args.addArray(juce::StringArray{"-copyts","-f","concat","-safe","0","-auto_convert","0","-i",manifest.getFile().getFullPathName()});
                }else args.addArray(juce::StringArray{"-ss",juce::String(key/sr,9),"-i",juce::String::fromUTF8(clip.source.c_str())});
                args.addArray(juce::StringArray{"-i",mix.getFile().getFullPathName(),
                    "-t",juce::String((last-first)/sr,9),"-map","0:v:0","-map","1:a:0",
                    "-c:v","copy","-c:a",out.hasFileExtension("mov")?"pcm_s24le":"aac","-ar","48000",
                    "-metadata:s:a:0","handler_name=MR Studio Mix","-disposition:a:0","default"});
                if(writeCamera){
                    args.addArray(juce::StringArray{"-map","0:a:0?","-metadata:s:a:1","handler_name=Camera","-disposition:a:1","0"});
                    if(multiple)args.addArray(juce::StringArray{"-filter:a:1","aresample=async=1:first_pts=0"});
                }
                args.add(result.getFile().getFullPathName());
                juce::ChildProcess process;
                if(!process.start(args))throw std::runtime_error("Cannot launch FFmpeg");
                const auto diagnostic=process.readAllProcessOutput();
                if(!process.waitForProcessToFinish(-1) || process.getExitCode()!=0 || result.getFile().getSize()==0)
                    throw std::runtime_error(("Video stream copy failed. No re-encoding. "+diagnostic.substring(0,240)).toStdString());
                {
                    VideoReader verify;
                    verify.open(result.getFile().getFullPathName().toStdString());
                    verify.verify((last-first)/sr,writeCamera,orientation);
                }
                if(out.exists() || !result.getFile().moveFileTo(out))throw std::runtime_error("Cannot save video file");
                safe->d.message="Video exported: "+range;
            });
        };
        if(destination!=juce::File{})return save(destination,includeCamera);
        auto* options=new juce::AlertWindow("Export Video","Start / End markers (stream copy)\nActual range: "+range+"\nVideo will not be re-encoded.",juce::MessageBoxIconType::NoIcon);
        options->addComboBox("format",{"MOV (PCM 24-bit / 48 kHz)","MP4 (AAC / 48 kHz)"},"Format");
        options->getComboBoxComponent("format")->setSelectedId(1,juce::dontSendNotification);
        options->addComboBox("audio",camera?juce::StringArray{"Mix only","Mix + Camera (separate tracks)"}:juce::StringArray{"Mix only"},"Audio");
        options->getComboBoxComponent("audio")->setSelectedId(1,juce::dontSendNotification);
        options->addButton("Export",1,juce::KeyPress(juce::KeyPress::returnKey));
        options->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
        options->enterModalState(true,juce::ModalCallbackFunction::create([safe=juce::Component::SafePointer<VideoLane>(this),options,save,range](int answer){
            if(!safe||answer!=1)return;
            const auto extension=options->getComboBoxComponent("format")->getSelectedId()==2?".mp4":".mov";
            const bool withCamera=options->getComboBoxComponent("audio")->getSelectedId()==2;
            auto dir=juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
            if(!safe->d.app.path().empty()){
                const auto projectFile=juce::File(juce::String(safe->d.app.path().wstring().c_str()));
                dir=projectFile.getParentDirectory().getChildFile("Mixdown");dir.createDirectory();
            }
            safe->chooser=std::make_unique<juce::FileChooser>("Export video | "+range,dir.getChildFile("Studio Mix"+juce::String(extension)),"*"+juce::String(extension));
            safe->chooser->launchAsync(juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::canSelectFiles,
                [save,withCamera,extension](const auto& fc){const auto out=fc.getResult();if(out!=juce::File{})save(out.withFileExtension(extension),withCamera);});
        }),true);
    }catch(const std::exception& e){d.message=juce::String::fromUTF8(e.what());}
}
