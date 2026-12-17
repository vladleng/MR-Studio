#include <mrs/arrangement.hpp>
#include <algorithm>
#include <stdexcept>
#include <cmath>
#include <set>
namespace mrs {
namespace {
Sample mapped_frame(double source,double ratio) {
    const auto frame=std::floor(static_cast<long double>(source)*ratio+0.5L);
    if(!std::isfinite(source)||!std::isfinite(ratio)||ratio<=0||source<0||!std::isfinite(frame)||frame>max_sample)throw std::invalid_argument("Invalid stretch frame mapping");
    return static_cast<Sample>(frame);
}

}
double audio_time_ratio(const Clip& c) noexcept {return c.stretch&&c.stretch->parameters.enabled?c.stretch->parameters.duration_ratio:1;}
Sample audio_source_span(const Clip& c) noexcept {return c.stretch?c.stretch->source_frames:c.length;}
Sample audio_output_offset(const Clip& c) {return c.stretch?mapped_frame(c.stretch->window_begin,audio_time_ratio(c)):c.source_offset;}
Sample audio_output_extent(const Clip& c) {return c.stretch?mapped_frame(static_cast<double>(c.stretch->source_frames),audio_time_ratio(c)):c.length;}
void validate_audio_stretch(const Clip& c) {
    if(!c.stretch)return;
    const auto& s=*c.stretch;
    if(c.midi||stretch::validate(s.parameters)!=stretch::Status::ok||s.source_frames<=0||s.source_frames>max_sample||
       !std::isfinite(s.window_begin)||!std::isfinite(s.window_end)||s.window_begin<0||s.window_end<=s.window_begin||s.window_end>static_cast<double>(s.source_frames))
        throw std::invalid_argument("Invalid audio stretch state");
    (void)audio_output_extent(c);
    if(mapped_frame(s.window_end,audio_time_ratio(c))-audio_output_offset(c)!=c.length)
        throw std::invalid_argument("Stretch window and clip duration differ");
}
void trim_audio_source(Clip& c,Sample start,Sample end,Sample raw_frames) {
    if(start<0||end<=start||end>max_sample||raw_frames<=0||raw_frames>max_sample)
        throw std::invalid_argument("Invalid trim bounds");
    if(c.stretch){
        validate_audio_stretch(c);
        auto& s=*c.stretch;
        const auto first=audio_output_offset(c)+start-c.start,last=first+end-start,extent=audio_output_extent(c);
        if(first<0||last>extent||c.source_offset>raw_frames||s.source_frames>raw_frames-c.source_offset)
            throw std::invalid_argument("Trim exceeds stretch source span");
        const auto ratio=audio_time_ratio(c);
        if(start!=c.start)s.window_begin=first==0?0:static_cast<double>(first)/ratio;
        if(end!=c.start+c.length)s.window_end=last==extent?static_cast<double>(s.source_frames):static_cast<double>(last)/ratio;
        c.start=start;c.length=end-start;validate_audio_stretch(c);
    }else{
        const auto offset=c.source_offset+start-c.start;
        if(offset<0||offset>raw_frames||end-start>raw_frames-offset)throw std::invalid_argument("Trim exceeds original audio source");
        c.start=start;c.length=end-start;c.source_offset=offset;
    }
    c.fade_in=std::min(c.fade_in,c.length);c.fade_out=std::min(c.fade_out,c.length);
}
void RemoveTrack::apply(Project& p) const {
    const auto it = std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t) { return t.id == id_; });
    if (it == p.tracks.end()) throw std::invalid_argument("unknown track");
    const auto destination = it->output; const auto hardware = it->hardware_outputs;
    for (auto& track : p.tracks) {
        if (track.output == id_) { track.output = destination; track.hardware_outputs = hardware; }
        std::erase_if(track.sends,[&](const auto& send) { return send.bus == id_; });
    }
    for(auto& folder:p.folders)if(folder.bus==id_)folder.bus.reset();
    std::erase_if(p.smart_arrangers,[&](const auto& arranger){return arranger.owner==id_;});
    for(auto& arranger:p.smart_arrangers)if(arranger.lead==id_)arranger.lead.reset();
    p.tracks.erase(it);
    std::erase_if(p.clips,[&](const auto& c) { return c.track == id_; });
}
void RemoveTracks::apply(Project& p) const {
    if(ids_.empty())throw std::invalid_argument("empty track selection");
    std::set<std::string> seen;
    for(const auto& id:ids_){
        if(!seen.insert(id.value).second)throw std::invalid_argument("duplicate track");
        if(std::none_of(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==id;}))
            throw std::invalid_argument("unknown track");
    }
    // One project transaction / graph rebuild / Undo entry for the entire set.
    // Existing routing rewrites also resolve chains of buses removed together.
    for(const auto& id:ids_)RemoveTrack{id}.apply(p);
}
void ReorderTrack::apply(Project& p) const {
    const auto it = std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t) { return t.id == id_; });
    if (it == p.tracks.end() || index_ >= p.tracks.size()) throw std::invalid_argument("invalid track position");
    auto track = *it; p.tracks.erase(it);
    p.tracks.insert(p.tracks.begin()+static_cast<std::ptrdiff_t>(index_),std::move(track));
}
void ImportAudio::apply(Project& p) const {
    if (clips_.empty() || (!tracks_.empty() && tracks_.size() != clips_.size())) throw std::invalid_argument("empty/invalid audio batch");
    for (std::size_t i = 0; i < clips_.size(); ++i) {
        if(!tracks_.empty()) {
            if(tracks_[i].kind!=TrackKind::audio||clips_[i].track!=tracks_[i].id)throw std::invalid_argument("invalid audio import");
        } else {
            const auto track=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==clips_[i].track;});
            if(track==p.tracks.end()||track->kind!=TrackKind::audio)throw std::invalid_argument("audio import requires an audio track");
        }
    }
    p.tracks.insert(p.tracks.end(),tracks_.begin(),tracks_.end());
    for (auto clip : clips_) {
        if (!clip.color) {
            const auto track = std::find_if(p.tracks.begin(), p.tracks.end(), [&](const auto& t) { return t.id == clip.track; });
            clip.color = track->default_clip_color();
        }
        p.clips.push_back(std::move(clip));
    }
}
void AddRecordedClip::apply(Project& p) const {
    const auto track = std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t) { return t.id == clip_.track; });
    if (track == p.tracks.end() || track->kind != TrackKind::audio || clip_.source.empty())
        throw std::invalid_argument("recording needs an existing audio track and source");
    auto clip = clip_;
    if (!clip.color) clip.color = track->default_clip_color();
    p.clips.push_back(std::move(clip));
}
namespace {
auto audio_clip(Project& p, const Id& id) {
    auto it = std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& clip) { return clip.id == id; });
    if (it == p.clips.end()) throw std::invalid_argument("unknown clip");
    auto track = std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t) { return t.id == it->track; });
    if (track == p.tracks.end() || track->kind != TrackKind::audio) throw std::invalid_argument("clip must be on an audio track");
    return it;
}
}
void MoveAudioClip::apply(Project& p) const {
    auto it = audio_clip(p,id_);
    auto target = std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t) { return t.id == track_; });
    if (target == p.tracks.end() || target->kind != TrackKind::audio || start_ < 0 || start_ > max_sample-it->length)
        throw std::invalid_argument("invalid audio clip destination");
    it->track = track_; it->start = start_;
}
void SetTrackStretchBackend::apply(Project& p) const {
    const auto it=std::find_if(p.tracks.begin(),p.tracks.end(),[&](const auto& t){return t.id==id_;});
    if(it==p.tracks.end()||it->kind!=TrackKind::audio)throw std::invalid_argument("Select an audio channel");
    if(backend_!=stretch::Backend::signalsmith&&backend_!=stretch::Backend::drums)throw std::invalid_argument("Invalid stretch mode");
    for(const auto& c:p.clips)if(c.track==id_&&c.stretch&&!stretch::supports(backend_,c.stretch->parameters))
        throw std::invalid_argument("MR Timestretch Drums supports time ratios 0.25–4 without pitch/formants; select Signalsmith");
    it->stretch_backend=backend_;
}
void SetAudioStretch::apply(Project& p) const {
    auto it=audio_clip(p,id_);auto& c=*it;
    if(stretch::validate(parameters_)!=stretch::Status::ok)throw std::invalid_argument("Invalid stretch parameters");
    if(std::any_of(p.ara_bindings.begin(),p.ara_bindings.end(),[&](const auto& b){return b.source==c.source;}))
        throw std::invalid_argument("Detach ARA processing before applying native time / pitch");
    if(reset_){
        if(!c.stretch)return;
        const auto begin=mapped_frame(c.stretch->window_begin,1),end=mapped_frame(c.stretch->window_end,1);
        if(end<=begin)throw std::invalid_argument("Source selection is shorter than one sample");
        c.source_offset+=begin;c.length=end-begin;c.stretch.reset();
        c.fade_in=std::min(c.fade_in,c.length);c.fade_out=std::min(c.fade_out,c.length);
    }else{
        if(c.pitch)throw std::invalid_argument("Render in Place or remove MR Pitch before applying native Time / Pitch");
        stretch_audio_source(c,parameters_,anchor_);
    }
}
void stretch_audio_source(Clip& c,stretch::Parameters parameters,StretchAnchor anchor) {
    const auto fixedEnd=c.start+c.length;
    if(!c.stretch)c.stretch=ClipStretch{parameters,c.length,0,static_cast<double>(c.length)};
    c.stretch->parameters=parameters;
    c.length=mapped_frame(c.stretch->window_end,audio_time_ratio(c))-audio_output_offset(c);
    if(anchor==StretchAnchor::end)c.start=fixedEnd-c.length;
    if(c.start<0||c.length<=0||c.length>max_sample-c.start)throw std::invalid_argument("Stretch produces invalid clip duration");
    validate_audio_stretch(c);
    c.fade_in=std::min(c.fade_in,c.length);c.fade_out=std::min(c.fade_out,c.length);
}
void TrimAudioClip::apply(Project& p) const {
    auto it = audio_clip(p,id_);
    trim_audio_source(*it,start_,end_,frames_);
}
void SplitAudioClip::apply(Project& p) const {
    auto it = audio_clip(p,id_);
    if (position_ <= it->start || position_ >= it->start+it->length || right_.value.empty())
        throw std::invalid_argument("split cursor must be inside the selected clip");
    auto right = *it;
    const auto left_length = position_-it->start;
    right.id = right_; right.start = position_; right.length -= left_length;
    if(it->stretch){
        const auto boundary=static_cast<double>(audio_output_offset(*it)+left_length)/audio_time_ratio(*it);
        it->stretch->window_end=boundary;right.stretch->window_begin=boundary;
    }else right.source_offset += left_length;
    it->length = left_length;
    it->fade_out=0;it->fade_curves.out=0;it->fade_in=std::min(it->fade_in,it->length);right.fade_in=0;right.fade_curves.in=0;right.fade_out=std::min(right.fade_out,right.length);
    p.clips.insert(it+1,std::move(right));
}
void RemoveAudioClip::apply(Project& p) const { p.clips.erase(audio_clip(p,id_)); }
Sample snap_to_grid(const Project& p, Sample position, Tick grid) {
    if (position < 0 || position > max_sample || grid <= 0 || grid > max_tick) throw std::invalid_argument("invalid snap position/grid");
    Timeline time(p.time,p.sample_rate); const auto tick = time.to_ticks(position);
    const auto snapped = static_cast<Tick>(std::llround(static_cast<double>(tick)/static_cast<double>(grid)))*grid;
    if (snapped < 0 || snapped > max_tick) throw std::invalid_argument("snap exceeds timeline");
    return time.to_samples(snapped);
}
} // namespace mrs
