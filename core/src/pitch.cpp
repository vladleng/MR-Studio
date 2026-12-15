#include <mrs/pitch.hpp>
#include <mrs/arrangement.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <map>
#include <set>

namespace mrs {
bool valid_pitch_curve(const PitchCurve& curve,Sample begin,Sample end) noexcept {
    if(curve.size()>max_pitch_curve_points)return false;
    auto previous=begin;
    for(const auto& point:curve){
        if(point.sample<=previous||point.sample>=end||!std::isfinite(point.semitones)||std::abs(point.semitones)>12)
            return false;
        previous=point.sample;
    }
    return true;
}
double drawn_pitch_offset(const PitchCurve& curve,Sample begin,Sample end,Sample sample) noexcept {
    if(curve.empty()||sample<=begin||sample>=end)return 0.0;
    const auto at=std::upper_bound(curve.begin(),curve.end(),sample,
        [](Sample s,const PitchCurvePoint& point){return s<point.sample;});
    const auto left=at==curve.begin()?PitchCurvePoint{begin,0.0}:*(at-1);
    const auto right=at==curve.end()?PitchCurvePoint{end,0.0}:*at;
    const auto t=static_cast<double>(sample-left.sample)/static_cast<double>(right.sample-left.sample);
    return std::lerp(left.semitones,right.semitones,t*t*(3.0-2.0*t));
}
} // namespace mrs
namespace mrs::pitch {
namespace {
bool digest(const std::string& value){
    return value.size()==64&&value.find_first_not_of("0123456789abcdef")==std::string::npos;
}
void validate(const Analysis& a){
    const auto& k=a.key;
    if(!digest(k.source_sha256)||!digest(k.recipe)||k.sample_rate<8000||k.sample_rate>768000||k.source_frames<=0||k.source_frames>max_sample||
       a.notes.size()>max_pitch_notes_per_clip||a.frames.size()>4000000)
        throw std::invalid_argument("Invalid pitch analysis identity or size");
    Sample end{};
    for(const auto& n:a.notes){
        if(n.begin<end||n.end<=n.begin||n.end>k.source_frames||!std::isfinite(n.midi_pitch)||n.midi_pitch<0||n.midi_pitch>127)
            throw std::invalid_argument("Invalid pitch analysis note");
        end=n.end;
    }
    Sample previous=-1;
    for(const auto& f:a.frames){
        if(f.source_sample<=previous||f.source_sample>=k.source_frames||!std::isfinite(f.hz)||f.hz<0||
           !std::isfinite(f.confidence)||f.confidence<0||f.confidence>1)
            throw std::invalid_argument("Invalid pitch analysis frame");
        previous=f.source_sample;
    }
}
}
std::shared_ptr<const Analysis> AnalysisCache::publish(Analysis value){
    validate(value);
    const std::lock_guard lock(mutex_);
    if(closed_)throw std::logic_error("MR Pitch analysis cache is closed");
    for(const auto& entry:entries_)if(entry->key==value.key){
        if(*entry!=value)throw std::invalid_argument("Conflicting pitch analysis for identical key");
        return entry;
    }
    auto entry=std::make_shared<const Analysis>(std::move(value));
    entries_.push_back(entry);
    return entry;
}
std::shared_ptr<const Analysis> AnalysisCache::find(const PitchAnalysisKey& key) const{
    const std::lock_guard lock(mutex_);
    if(closed_)return {};
    for(const auto& entry:entries_)if(entry->key==key)return entry;
    return {};
}
void AnalysisCache::clear(){
    const std::lock_guard lock(mutex_);
    entries_.clear();
}
void AnalysisCache::close(){
    const std::lock_guard lock(mutex_);
    entries_.clear();
    closed_=true;
}
bool AnalysisCache::closed() const{
    const std::lock_guard lock(mutex_);
    return closed_;
}
Session::Session(std::shared_ptr<const Project> project):project_(std::move(project)){
    if(!project_)throw std::invalid_argument("Missing MR Pitch project");
    project_id_=project_->id;
}
Session::~Session(){close();}
void Session::update(std::shared_ptr<const Project> project){
    if(closed_)throw std::logic_error("MR Pitch project session is closed");
    if(!project||project->id!=project_id_)throw std::invalid_argument("MR Pitch session cannot change project identity");
    project_=std::move(project);
}
void Session::close(){
    if(closed_)return;
    closed_=true;
    cancellation_.request_stop();
    project_.reset();
    cache_->close();
}
std::shared_ptr<const Clip> Session::find(const Id& id) const noexcept{
    if(closed_||!project_)return {};
    const auto snapshot=project_;
    const auto at=std::find_if(snapshot->clips.begin(),snapshot->clips.end(),[&](const auto& c){return c.id==id&&c.pitch.has_value();});
    return at==snapshot->clips.end()?std::shared_ptr<const Clip>{}:std::shared_ptr<const Clip>(snapshot,&*at);
}
std::vector<InstanceView> Session::instances(const Id& active_track) const{
    std::vector<InstanceView> result;
    if(closed_||!project_)return result;
    for(const auto& track:project_->tracks)for(const auto& clip:project_->clips){
        if(clip.track!=track.id||!clip.pitch)continue;
        const double base=static_cast<double>(clip.source_offset);
        const double first=clip.stretch?base+clip.stretch->window_begin:base;
        const double last=clip.stretch?base+clip.stretch->window_end:base+static_cast<double>(clip.length);
        result.push_back({clip.id,clip.track,clip.start,clip.length,first,last,audio_time_ratio(clip),clip.track==active_track});
    }
    return result;
}
std::vector<InstanceView> Session::instances_for_edit(const std::vector<Id>& editable_clips) const{
    auto result=instances(Id{});
    std::set<std::string> allowed;
    for(const auto& id:editable_clips)allowed.insert(id.value);
    for(auto& view:result)view.editable=allowed.contains(view.clip.value);
    return result;
}
std::vector<MidiReferenceNote> Session::midi_reference(const Id& source,bool entire_track) const{
    std::vector<MidiReferenceNote> result;
    if(closed_||!project_)return result;
    const Timeline timeline(project_->time,project_->sample_rate);
    for(const auto& clip:project_->clips){
        if(!clip.midi||(entire_track?clip.track!=source:clip.id!=source))continue;
        const auto& midi=*clip.midi;
        for(const auto& note:midi.notes){
            // Identical half-open source-window clipping to MergeMidiClips.
            const auto first=std::max(note.start,midi.source_offset);
            const auto last=std::min(note.start+note.length,midi.source_offset+midi.length);
            if(first>=last)continue;
            const auto begin=midi.start+(first-midi.source_offset);
            const auto end=midi.start+(last-midi.source_offset);
            result.push_back({clip.id,clip.track,note.id,begin,end,
                timeline.to_samples(begin),timeline.to_samples(end),note.pitch});
        }
    }
    std::stable_sort(result.begin(),result.end(),[](const auto& a,const auto& b){
        return a.begin_tick<b.begin_tick;
    });
    return result;
}
std::shared_ptr<const Analysis> Session::find_analysis(const PitchAnalysisKey& key) const{
    return cache_->find(key);
}
void SetInstance::apply(Project& project) const{
    const auto at=std::find_if(project.clips.begin(),project.clips.end(),[&](const auto& c){return c.id==expected_.id;});
    if(at==project.clips.end()||*at!=expected_||at->midi)
        throw std::invalid_argument("MR Pitch target changed; retry edit");
    if(next_&&at->stretch)
        throw std::invalid_argument("Render in Place or reset native Time / Pitch before enabling MR Pitch");
    at->pitch=next_;
}
std::vector<PitchSegment> effective_segments(const Analysis& analysis,const PitchInstance& instance){
    if(analysis.key!=instance.analysis)
        throw std::invalid_argument("MR Pitch segmentation analysis changed");
    if(!instance.segments.empty())return instance.segments;
    std::vector<PitchSegment> notes;
    notes.reserve(analysis.notes.size());
    for(const auto& note:analysis.notes)notes.push_back({note.begin,note.end,note.midi_pitch});
    return notes;
}
void ResegmentNote::apply(Project& project) const{
    const auto& clip=expected_;
    if(!clip.pitch||clip.midi||clip.stretch||!analysis_)
        throw std::invalid_argument("Invalid MR Pitch segmentation target");
    auto next=*clip.pitch;
    auto notes=effective_segments(*analysis_,next);
    if(index_>=notes.size())throw std::invalid_argument("Invalid MR Pitch segment");
    const auto visible=[&](const PitchSegment& n){
        return n.end>clip.source_offset&&n.begin<clip.source_offset+clip.length;
    };
    auto& left=notes[index_];
    if(!visible(left))throw std::invalid_argument("MR Pitch segment is outside the visible clip");
    if(cut_){
        if(*cut_<=left.begin||*cut_>=left.end||*cut_<=clip.source_offset||
           *cut_>=clip.source_offset+clip.length||notes.size()>=max_pitch_notes_per_clip)
            throw std::invalid_argument("Invalid MR Pitch split position");
        auto right=left;right.begin=*cut_;left.end=*cut_;
        notes.insert(notes.begin()+static_cast<std::ptrdiff_t>(index_+1),right);
    }else{
        if(index_+1>=notes.size()||!visible(notes[index_+1]))
            throw std::invalid_argument("No adjacent visible MR Pitch segment");
        const auto right=notes[index_+1];
        // Center is a display anchor only. Neither the original note coverage
        // nor any existing correction span is replaced by this merged interval.
        const auto a=static_cast<double>(left.end-left.begin);
        const auto b=static_cast<double>(right.end-right.begin);
        if(left.midi_pitch!=right.midi_pitch)
            left.midi_pitch=std::lerp(left.midi_pitch,right.midi_pitch,b/(a+b));
        left.end=right.end;
        notes.erase(notes.begin()+static_cast<std::ptrdiff_t>(index_+1));
    }
    // Canonicalize an exact return to the original analysis (no extra wire state).
    auto original=next;original.segments.clear();
    next.segments=notes==effective_segments(*analysis_,original)?
        std::vector<PitchSegment>{}:std::move(notes);
    SetInstance{clip,std::move(next)}.apply(project);
}
double chromatic_center_offset(double original_pitch,double manual_shift,double strength) noexcept {
    // Both the preview and the command derive the target from the manual center.
    const auto center=original_pitch+manual_shift;
    return guided_center_offset(original_pitch,manual_shift,strength,static_cast<int>(std::round(center)));
}
double guided_center_offset(double original_pitch,double manual_shift,double strength,int target) noexcept {
    const auto adjustment=(target-original_pitch-manual_shift)*strength;
    return std::clamp(manual_shift+adjustment,-48.0,48.0)-manual_shift;
}
std::optional<int> nearest_scale_pitch(double pitch,int root,std::uint16_t intervals) noexcept {
    if(!std::isfinite(pitch)||pitch<0||pitch>127||root<0||root>11||!(intervals&0x0fff))return {};
    // A nonempty scale repeats every 12 steps. Visit higher pitches first
    // so equidistant notes use the same tie direction as chromatic rounding.
    const auto center=static_cast<int>(std::floor(pitch));
    std::optional<int> nearest;
    for(int key=std::min(127,center+12);key>=std::max(0,center-11);--key){
        if(!(intervals&(1u<<((key-root+12)%12))))continue;
        if(!nearest||std::abs(pitch-key)<std::abs(pitch-*nearest))nearest=key;
    }
    return nearest;
}
PhraseEdges phrase_edges(const std::vector<NoteSelection>& selection){
    PhraseEdges edges;
    Sample first{},last{};
    for(const auto& group:selection){
        if(!group.analysis)continue;
        const auto& clip=group.expected;
        for(const auto index:group.notes){
            if(index>=group.analysis->notes.size())continue;
            const auto& note=group.analysis->notes[index];
            const auto begin=std::max(note.begin,clip.source_offset);
            const auto end=std::min(note.end,clip.source_offset+clip.length);
            if(begin>=end)continue;
            const auto at=clip.start+(begin-clip.source_offset),until=clip.start+(end-clip.source_offset);
            if(!edges.left||at<first){edges.left=NoteAddress{clip.id,index};first=at;}
            if(!edges.right||until>last){edges.right=NoteAddress{clip.id,index};last=until;}
        }
    }
    return edges;
}
namespace {
void shift_segments(PitchInstance& instance,const NoteSelection& group,double delta){
    const auto notes=effective_segments(*group.analysis,instance);
    std::vector<PitchSegment> selected;
    std::set<std::size_t> indices;
    for(const auto index:group.notes){
        if(index>=notes.size()||!indices.insert(index).second)
            throw std::invalid_argument("Invalid MR Pitch selected segment");
        const auto& note=notes[index];
        if(note.end<=group.expected.source_offset||note.begin>=group.expected.source_offset+group.expected.length)
            throw std::invalid_argument("MR Pitch segment is outside the visible clip");
        selected.push_back(note);
    }
    if(delta==0.0)return;
    std::sort(selected.begin(),selected.end(),[](const auto& a,const auto& b){return a.begin<b.begin;});
    // A boundary sweep retains every unaffected span exactly. Do not copy
    // inherited Drift/Slopes/Draw Pitch into the new segmentation.
    std::vector<Sample> boundaries;
    boundaries.reserve(2*(selected.size()+instance.segment_shifts.size()));
    for(const auto& n:selected){boundaries.push_back(n.begin);boundaries.push_back(n.end);}
    for(const auto& n:instance.segment_shifts){boundaries.push_back(n.begin);boundaries.push_back(n.end);}
    std::sort(boundaries.begin(),boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(),boundaries.end()),boundaries.end());
    std::vector<PitchShiftSpan> result;
    std::size_t old{},target{};
    for(std::size_t i=1;i<boundaries.size();++i){
        const auto begin=boundaries[i-1],end=boundaries[i];
        while(old<instance.segment_shifts.size()&&instance.segment_shifts[old].end<=begin)++old;
        while(target<selected.size()&&selected[target].end<=begin)++target;
        auto shift=old<instance.segment_shifts.size()&&instance.segment_shifts[old].begin<=begin?
            instance.segment_shifts[old].semitones:0.0;
        const bool changed=target<selected.size()&&selected[target].begin<=begin;
        if(changed)shift+=delta;
        if(!std::isfinite(shift)||std::abs(shift)>48.0)
            throw std::invalid_argument("MR Pitch segment shift exceeds note range");
        if(std::abs(shift)<=1.0e-9)continue;
        if(changed){
            // Validate actual inherited note ranges as well as exposed
            // segmentation. On a merge, different source notes can coexist.
            const auto check=[&](double original,double total){
                if(!std::isfinite(total)||std::abs(total)>48.0||original+total<0.0||original+total>127.0)
                    throw std::invalid_argument("MR Pitch segment shift exceeds note range");
            };
            auto at=std::upper_bound(instance.edits.begin(),instance.edits.end(),begin,
                [](Sample s,const PitchNoteEdit& edit){return s<edit.end;});
            for(auto e=at;e!=instance.edits.end()&&e->begin<end;++e)
                check(e->original_pitch,e->pitch_shift()+shift);
            auto n=std::upper_bound(group.analysis->notes.begin(),group.analysis->notes.end(),begin,
                [](Sample s,const AnalysisNote& note){return s<note.end;});
            for(;n!=group.analysis->notes.end()&&n->begin<end;++n){
                auto position=std::max(begin,n->begin);
                const auto until=std::min(end,n->end);
                while(at!=instance.edits.end()&&at->end<=position)++at;
                auto e=at;
                for(;e!=instance.edits.end()&&e->begin<until;++e){
                    if(e->begin>position)check(n->midi_pitch,shift);
                    position=std::max(position,e->end);
                    if(position>=until)break;
                }
                if(position<until)check(n->midi_pitch,shift);
            }
        }
        if(!result.empty()&&result.back().end==begin&&result.back().semitones==shift)
            result.back().end=end;
        else result.push_back({begin,end,shift});
        if(result.size()>max_pitch_notes_per_clip)
            throw std::invalid_argument("Too many MR Pitch segment shifts");
    }
    instance.segment_shifts=std::move(result);
}
}
void EditSelectedNotes::apply(Project& project) const{
    if(selection_.empty()||(relative_semitones_&&!std::isfinite(*relative_semitones_)))
        throw std::invalid_argument("Invalid MR Pitch group selection or shift");
    const auto valid=[](std::optional<double> value,double low,double high){
        return !value||(std::isfinite(*value)&&*value>=low&&*value<=high);
    };
    if(correction_&&(relative_semitones_||!valid(correction_->center,0,1)||!valid(correction_->drift,0,1)||
        !valid(correction_->modulation,0,2)||!valid(correction_->left_slope,-12,12)||!valid(correction_->right_slope,-12,12)))
        throw std::invalid_argument("Invalid MR Pitch correction strength");
    const auto edges=correction_&&(correction_->left_slope||correction_->right_slope)?phrase_edges(selection_):PhraseEdges{};
    std::set<std::string> clips;
    for(const auto& group:selection_){
        const auto& clip=group.expected;
        if(!clips.insert(clip.id.value).second||!clip.pitch||clip.midi||clip.stretch||
           !group.analysis||group.analysis->key!=clip.pitch->analysis||group.notes.empty())
            throw std::invalid_argument("Invalid MR Pitch group target");
        auto next=*clip.pitch;
        if(!next.segments.empty()||!next.segment_shifts.empty()){
            // Until the tool controls are connected, require the caller to
            // explicitly address the effective segmentation. Do not silently
            // interpret the original-analysis UI's indices as segment indices.
            if(!group.effective_segment_indices)
                throw std::invalid_argument("MR Pitch segmented correction requires segment-aware editing");
            if(correction_||!relative_semitones_)
                throw std::invalid_argument("MR Pitch segmented contour/restore is not available yet");
            shift_segments(next,group,*relative_semitones_);
            SetInstance{clip,std::move(next)}.apply(project);
            continue;
        }
        std::map<Sample,PitchNoteEdit> edits;
        for(const auto& edit:next.edits)edits.emplace(edit.begin,edit);
        std::set<std::size_t> selected;
        for(const auto index:group.notes){
            if(index>=group.analysis->notes.size()||!selected.insert(index).second)
                throw std::invalid_argument("Invalid MR Pitch selected note");
            const auto& note=group.analysis->notes[index];
            if(note.begin<0||note.end<=note.begin||note.end>next.analysis.source_frames||
               !std::isfinite(note.midi_pitch)||note.midi_pitch<0||note.midi_pitch>127||
               note.end<=clip.source_offset||note.begin-clip.source_offset>=clip.length)
                throw std::invalid_argument("MR Pitch selected note is outside the visible clip");
            const auto at=edits.find(note.begin);
            if(at!=edits.end()&&(at->second.end!=note.end||at->second.original_pitch!=note.midi_pitch))
                throw std::invalid_argument("MR Pitch selected note changed; retry edit");
            if(!relative_semitones_&&!correction_){
                if(at!=edits.end())edits.erase(at);
                continue;
            }
            auto edit=at==edits.end()?PitchNoteEdit{note.begin,note.end,note.midi_pitch}:at->second;
            if(correction_){
                if(correction_->center){
                    if(const auto target=group.center_targets.find(index);target!=group.center_targets.end()){
                        if(target->second<0||target->second>127||std::abs(target->second-note.midi_pitch)>48)
                            throw std::invalid_argument("MR Pitch correction target is outside the note range");
                        edit.center_offset=guided_center_offset(note.midi_pitch,edit.semitones,*correction_->center,target->second);
                        edit.center_strength=*correction_->center>0?correction_->center:std::nullopt;
                    }else if(correction_->mode==TargetMode::chromatic){
                        edit.center_offset=chromatic_center_offset(note.midi_pitch,edit.semitones,*correction_->center);
                        edit.center_strength=*correction_->center>0?correction_->center:std::nullopt;
                    }
                }
                if(correction_->drift)edit.drift_correction=*correction_->drift;
                if(correction_->modulation)edit.contour.modulation=*correction_->modulation;
                if(correction_->left_slope&&edges.left&&edges.left->clip==clip.id&&edges.left->index==index)
                    edit.contour.left_slope=*correction_->left_slope;
                if(correction_->right_slope&&edges.right&&edges.right->clip==clip.id&&edges.right->index==index)
                    edit.contour.right_slope=*correction_->right_slope;
                if(const auto curve=group.drawn_curves.find(index);curve!=group.drawn_curves.end()){
                    if(!valid_pitch_curve(curve->second,note.begin,note.end))
                        throw std::invalid_argument("Invalid drawn MR Pitch curve");
                    edit.drawn_curve=curve->second;
                }
            }else if(*relative_semitones_!=0.0){
                const auto shift=edit.pitch_shift()+*relative_semitones_;
                // A manual drag establishes a new baseline for the macro.
                edit.semitones=shift;
                edit.center_offset=0.0;
                edit.center_strength.reset();
            }
            const auto shift=edit.pitch_shift();
            if(!std::isfinite(shift)||shift< -48||shift>48||
               note.midi_pitch+shift<0||note.midi_pitch+shift>127)
                throw std::invalid_argument("MR Pitch group shift exceeds note range");
            if(edit.semitones==0.0&&edit.center_offset==0.0&&edit.drift_correction==0.0&&!edit.center_strength&&
               edit.contour==PitchContour{}&&edit.drawn_curve.empty()){
                if(at!=edits.end())edits.erase(at);
            }else edits.insert_or_assign(note.begin,edit);
        }
        next.edits.clear();
        next.edits.reserve(edits.size());
        for(const auto& entry:edits)next.edits.push_back(entry.second);
        // Reuse the single-instance baseline/eligibility contract. ProjectStore
        // applies all groups to a private candidate before one validation and
        // publication, so a stale later target cannot commit a partial edit.
        SetInstance{clip,std::move(next)}.apply(project);
    }
}
} // namespace mrs::pitch
