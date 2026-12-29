#include <mrs/pitch.hpp>
#include <mrs/arrangement.hpp>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <stdexcept>
#include <map>
#include <set>

namespace mrs {
bool valid_pitch_timing(const std::vector<PitchTimingAnchor>& timing, Sample source_frames) noexcept {
    if (timing.empty())
        return true;
    if (timing.size() < 3 || timing.size() > max_pitch_timing_anchors ||
        timing.front() != PitchTimingAnchor{} ||
        timing.back() != PitchTimingAnchor{source_frames, source_frames})
        return false;
    bool shifted = false;
    for (std::size_t i = 1; i < timing.size(); ++i) {
        if (timing[i].source <= timing[i - 1].source || timing[i].output <= timing[i - 1].output)
            return false;
        shifted = shifted || timing[i].source != timing[i].output;
    }
    return shifted;
}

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
bool valid_segment_override(const PitchSegmentOverride& n,Sample frames) noexcept {
    if(n.domain_begin<0||n.begin<n.domain_begin||n.end<=n.begin||n.domain_end<n.end||
       n.domain_end>frames||!std::isfinite(n.value)||!std::isfinite(n.reference))return false;
    using P=PitchSegmentParameter;
    if(n.parameter!=P::draw&&!n.curve.empty())return false;
    switch(n.parameter){
        case P::restore:return n.value==0.0&&n.reference==0.0;
        case P::center:return std::abs(n.value)<=48.0&&n.reference>=0.0&&n.reference<=1.0;
        case P::drift:return n.value>=0.0&&n.value<=1.0&&n.reference>=0.0&&n.reference<=127.0;
        case P::modulation:return n.value>=0.0&&n.value<=2.0&&n.reference>=0.0&&n.reference<=127.0;
        case P::left_slope:case P::right_slope:return std::abs(n.value)<=12.0&&n.reference==0.0;
        case P::transition:return n.value!=0.0&&std::abs(n.value)<=1.0&&n.reference==0.0&&
            (n.domain_end-n.domain_begin)%2==0;
        case P::draw:return n.value==0.0&&n.reference==0.0&&
            valid_pitch_curve(n.curve,n.domain_begin,n.domain_end);
    }
    return false;
}
bool valid_segment_pitch_ranges(const PitchInstance& instance,const std::vector<PitchSegment>& original_notes){
    if(instance.segment_shifts.empty()&&instance.segment_overrides.empty())return true;
    // Sweep original note, manual shift, restore and center boundaries. In
    // particular, a restored base must not be counted again when dragging.
    std::vector<Sample> boundaries;
    const auto append=[&](const auto& range){boundaries.push_back(range.begin);boundaries.push_back(range.end);};
    for(const auto& note:original_notes)append(note);
    for(const auto& edit:instance.edits)append(edit);
    for(const auto& span:instance.segment_shifts)append(span);
    std::vector<const PitchSegmentOverride*> resets,centers;
    for(const auto& n:instance.segment_overrides){
        if(n.parameter==PitchSegmentParameter::restore){resets.push_back(&n);append(n);}
        if(n.parameter==PitchSegmentParameter::center){centers.push_back(&n);append(n);}
    }
    std::sort(boundaries.begin(),boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(),boundaries.end()),boundaries.end());
    std::size_t base{},note{},shift{},reset{},center{};
    for(std::size_t i=1;i<boundaries.size();++i){
        const auto at=boundaries[i-1];
        while(base<instance.edits.size()&&instance.edits[base].end<=at)++base;
        while(note<original_notes.size()&&original_notes[note].end<=at)++note;
        while(shift<instance.segment_shifts.size()&&instance.segment_shifts[shift].end<=at)++shift;
        while(reset<resets.size()&&resets[reset]->end<=at)++reset;
        while(center<centers.size()&&centers[center]->end<=at)++center;
        const auto* edit=base<instance.edits.size()&&instance.edits[base].begin<=at?&instance.edits[base]:nullptr;
        const auto* original=note<original_notes.size()&&original_notes[note].begin<=at?&original_notes[note]:nullptr;
        if(!edit&&!original)continue;
        const bool restored=reset<resets.size()&&resets[reset]->begin<=at;
        const auto manual=!restored&&edit?edit->semitones:0.0;
        const auto offset=center<centers.size()&&centers[center]->begin<=at?centers[center]->value:
            (!restored&&edit?edit->center_offset:0.0);
        const auto extra=shift<instance.segment_shifts.size()&&instance.segment_shifts[shift].begin<=at?
            instance.segment_shifts[shift].semitones:0.0;
        const auto total=manual+offset+extra;
        const auto pitch=edit?edit->original_pitch:original->midi_pitch;
        if(!std::isfinite(total)||std::abs(total)>48.0||pitch+total<0.0||pitch+total>127.0)return false;
    }
    return true;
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
static Sample map_timing_sample(const std::vector<PitchTimingAnchor>& anchors, Sample sample,
                                Sample PitchTimingAnchor::*from, Sample PitchTimingAnchor::*to) {
    const auto right = std::upper_bound(anchors.begin(), anchors.end(), sample,
        [from](Sample value, const PitchTimingAnchor& anchor) { return value < anchor.*from; });
    if (right == anchors.begin() || right == anchors.end())
        return sample;
    const auto& left = *std::prev(right);
    const auto fraction = static_cast<double>(sample - left.*from) /
                          static_cast<double>((*right).*from - left.*from);
    return left.*to + static_cast<Sample>(std::llround(fraction *
           static_cast<double>((*right).*to - left.*to)));
}
Sample timing_output_sample(const std::vector<PitchTimingAnchor>& anchors, Sample source) {
    return map_timing_sample(anchors,source,&PitchTimingAnchor::source,&PitchTimingAnchor::output);
}
Sample timing_source_sample(const std::vector<PitchTimingAnchor>& anchors, Sample output) {
    return map_timing_sample(anchors,output,&PitchTimingAnchor::output,&PitchTimingAnchor::source);
}
std::optional<Sample> timing_vowel_attack(const Analysis& analysis, const PitchSegment& note) {
    auto frame = std::lower_bound(analysis.frames.begin(), analysis.frames.end(), note.begin,
        [](const PitchFrame& value, Sample begin) { return value.source_sample < begin; });
    const auto voiced = [](const PitchFrame& value) { return value.hz > 0 && value.confidence >= .5f; };
    for (; frame != analysis.frames.end() && frame->source_sample < note.end; ++frame) {
        const auto next = std::next(frame);
        if (next != analysis.frames.end() && next->source_sample < note.end && voiced(*frame) && voiced(*next))
            return frame->source_sample;
    }
    return {};
}

TimingMove plan_timing_move(const std::vector<PitchSegment>& notes,
                            const std::vector<TimingBoundary>& selection,
                            Sample clip_begin, Sample clip_end, Sample requested_delta) {
    if (clip_begin < 0 || clip_begin >= clip_end || selection.empty())
        throw std::invalid_argument("Invalid MR Pitch timing selection");

    // One entry per source sample ties together the two edges of a shared boundary.
    std::map<Sample, bool> boundaries;
    Sample previous_end{};
    for (const auto& note : notes) {
        if (note.begin < previous_end || note.end <= note.begin)
            throw std::invalid_argument("Invalid MR Pitch timing segments");
        boundaries.try_emplace(note.begin, false);
        boundaries.try_emplace(note.end, false);
        previous_end = note.end;
    }

    Sample minimum_delta = clip_begin - clip_end;
    Sample maximum_delta = clip_end - clip_begin;
    for (const auto& boundary : selection) {
        if (boundary.note >= notes.size())
            throw std::invalid_argument("Invalid MR Pitch timing note");
        const auto& note = notes[boundary.note];
        if (boundary.edge == TimingEdge::attack)
            throw std::invalid_argument("Resolve the MR Pitch vowel attack before planning the move");
        const auto sample = boundary.edge == TimingEdge::begin ? note.begin : note.end;
        if (sample < clip_begin || sample > clip_end)
            throw std::invalid_argument("MR Pitch timing edge is outside the visible clip");
        boundaries.at(sample) = true;
        minimum_delta = std::max(minimum_delta, clip_begin - sample);
        maximum_delta = std::min(maximum_delta, clip_end - sample);
    }

    // Keep distinct anchors distinct. A zero-length interval would either
    // erase source material or make the inverse timing map ambiguous.
    for (auto right = std::next(boundaries.begin()); right != boundaries.end(); ++right) {
        const auto left = std::prev(right);
        if (left->second == right->second)
            continue;
        const auto distance = right->first - left->first - 1;
        if (left->second)
            maximum_delta = std::min(maximum_delta, distance);
        else
            minimum_delta = std::max(minimum_delta, -distance);
    }

    TimingMove move{std::clamp(requested_delta, minimum_delta, maximum_delta), notes};
    for (auto& note : move.segments) {
        if (boundaries.at(note.begin))
            note.begin += move.delta;
        if (boundaries.at(note.end))
            note.end += move.delta;
    }
    return move;
}
NoteTimingPreview preview_note_timing(const Clip& clip,const Analysis& analysis,
                                      const std::vector<TimingBoundary>& selection,Sample requested_delta, bool share_lead_in) {
    if (!clip.pitch || clip.pitch->bypass || clip.midi || clip.stretch)
        throw std::invalid_argument("Invalid MR Pitch timing target");
    const auto& instance = *clip.pitch;
    const auto original_notes = effective_segments(analysis, instance);
    auto source_notes = original_notes;
    std::vector<TimingBoundary> edges;
    edges.reserve(selection.size());
    if (std::any_of(selection.begin(), selection.end(), [](auto edge) { return edge.edge == TimingEdge::attack; })) {
        // A vowel attack becomes a timing anchor only; the editable note
        // segmentation and the pitch edits retain their original bounds.
        source_notes.clear();
        std::size_t attacks{};
        for (std::size_t i = 0; i < original_notes.size(); ++i) {
            const auto& note = original_notes[i];
            const auto edge = std::find_if(selection.begin(), selection.end(),
                [i](auto item) { return item.note == i && item.edge == TimingEdge::attack; });
            if (edge != selection.end()) {
                const auto attack = timing_vowel_attack(analysis, note);
                if (!attack) throw std::invalid_argument("No voiced vowel attack found in the selected note");
                // A lead-in with no stretchable samples can travel intact
                // with the vowel. The preceding vowel takes up the change.
                if (share_lead_in && !source_notes.empty() && source_notes.back().end < note.begin)
                    edges.push_back({source_notes.size()-1, TimingEdge::end});
                edges.push_back({source_notes.size(), TimingEdge::begin});
                if (*attack > note.begin) {
                    source_notes.push_back({note.begin, *attack, note.midi_pitch});
                    edges.push_back({source_notes.size(), TimingEdge::begin});
                }
                ++attacks;
                source_notes.push_back({*attack, note.end, note.midi_pitch});
            } else source_notes.push_back(note);
        }
        if (attacks != selection.size())
            throw std::invalid_argument("Invalid MR Pitch vowel attack selection");
    } else edges = selection;
    auto visible_notes = source_notes;
    for (auto& note : visible_notes) {
        note.begin = timing_output_sample(instance.timing, note.begin);
        note.end = timing_output_sample(instance.timing, note.end);
    }
    const auto source_end = instance.analysis.source_frames;
    const auto clip_begin = clip.source_offset;
    const auto clip_end = clip_begin + clip.length;
    for (const auto& boundary : edges) {
        if (boundary.note >= source_notes.size())
            throw std::invalid_argument("Invalid MR Pitch timing note");
        const auto& note = source_notes[boundary.note];
        const auto sample = boundary.edge == TimingEdge::begin ? note.begin : note.end;
        if (sample == 0 || sample == source_end)
            throw std::invalid_argument("MR Pitch timing cannot move the source endpoints");
    }
    // Implicit source endpoints are fixed. A one-sample margin also keeps a
    // moved interior anchor from coinciding with either endpoint.
    const auto move = plan_timing_move(visible_notes, edges, std::max(Sample{1}, clip_begin),
                                       std::min(source_end - 1, clip_end), requested_delta);
    if (move.delta == 0)
        return {0,instance.timing};

    // A gesture is a warp of the current output, composed with the existing
    // source map. The original note and pitch correction coordinates stay valid.
    std::map<Sample, Sample> gesture{{0, 0}, {source_end, source_end}};
    std::set<Sample> sources{0, source_end};
    for (const auto& anchor : instance.timing)
        sources.insert(anchor.source);
    for (std::size_t i = 0; i < source_notes.size(); ++i) {
        const auto& source = source_notes[i];
        const auto& before = visible_notes[i];
        const auto& after = move.segments[i];
        gesture.insert_or_assign(before.begin, after.begin);
        gesture.insert_or_assign(before.end, after.end);
        sources.insert(source.begin);
        sources.insert(source.end);
    }
    std::vector<PitchTimingAnchor> output_warp;
    output_warp.reserve(gesture.size());
    for (const auto& [before, after] : gesture)
        output_warp.push_back({before, after});
    std::vector<PitchTimingAnchor> composed;
    composed.reserve(sources.size());
    for (const auto source : sources)
        composed.push_back({source, timing_output_sample(output_warp, timing_output_sample(instance.timing, source))});
    if (std::none_of(composed.begin(), composed.end(), [](const auto& anchor) { return anchor.source != anchor.output; }))
        composed.clear();
    if (!valid_pitch_timing(composed, source_end))
        throw std::invalid_argument("MR Pitch timing would collapse an existing anchor");
    return {move.delta,std::move(composed)};
}
void MoveNoteTiming::apply(Project& project) const {
    if (!analysis_)
        throw std::invalid_argument("Invalid MR Pitch timing analysis");
    auto plan=preview_note_timing(expected_,*analysis_,selection_,delta_,share_lead_in_);
    auto next=*expected_.pitch;
    next.timing=std::move(plan.anchors);
    SetInstance{expected_, std::move(next)}.apply(project);
}
void ResegmentNote::apply(Project& project) const{
    const auto& clip=expected_;
    if(!clip.pitch||clip.midi||clip.stretch||!analysis_)
        throw std::invalid_argument("Invalid MR Pitch segmentation target");
    auto next=*clip.pitch;
    auto notes=effective_segments(*analysis_,next);
    if(index_>=notes.size())throw std::invalid_argument("Invalid MR Pitch segment");
    const auto output=[&](Sample sample) {
        return next.bypass?sample:timing_output_sample(next.timing,sample);
    };
    const auto visible=[&](const PitchSegment& n){
        return output(n.end)>clip.source_offset&&output(n.begin)<clip.source_offset+clip.length;
    };
    auto& left=notes[index_];
    if(!visible(left))throw std::invalid_argument("MR Pitch segment is outside the visible clip");
    if(cut_){
        const auto cut_output=output(*cut_);
        if(*cut_<=left.begin||*cut_>=left.end||
           cut_output<=std::max(clip.source_offset,output(left.begin))||
           cut_output>=std::min(clip.source_offset+clip.length,output(left.end))||
           notes.size()>=max_pitch_notes_per_clip)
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
        const bool effective=group.effective_segment_indices&&clip.pitch&&
            group.analysis->key==clip.pitch->analysis;
        const auto notes=effective?effective_segments(*group.analysis,*clip.pitch):std::vector<PitchSegment>{};
        for(const auto index:group.notes){
            if(index>=(effective?notes.size():group.analysis->notes.size()))continue;
            const auto begin=std::max(effective?notes[index].begin:group.analysis->notes[index].begin,clip.source_offset);
            const auto end=std::min(effective?notes[index].end:group.analysis->notes[index].end,clip.source_offset+clip.length);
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
        if(!result.empty()&&result.back().end==begin&&result.back().semitones==shift)
            result.back().end=end;
        else result.push_back({begin,end,shift});
        if(result.size()>max_pitch_notes_per_clip)
            throw std::invalid_argument("Too many MR Pitch segment shifts");
    }
    instance.segment_shifts=std::move(result);
}

using Parameter=PitchSegmentParameter;
// Clip the *support*, not the parameter domain. This is what preserves the
// old curve/filter when a correction overwrites only part of its interval.
template<class Span> void subtract_support(std::vector<Span>& spans,Sample begin,Sample end,
                                           auto&& predicate){
    std::vector<Span> result;
    result.reserve(spans.size()+1);
    for(const auto& span:spans){
        if(!predicate(span)||span.end<=begin||span.begin>=end){result.push_back(span);continue;}
        if(span.begin<begin){auto left=span;left.end=begin;result.push_back(std::move(left));}
        if(span.end>end){auto right=span;right.begin=end;result.push_back(std::move(right));}
    }
    spans=std::move(result);
}
void set_override(PitchInstance& instance,const PitchSegment& note,Parameter parameter,
                  double value=0.0,double reference=0.0,PitchCurve curve={}){
    PitchSegmentOverride item{note.begin,note.end,note.begin,note.end,parameter,value,reference,std::move(curve)};
    if(!valid_segment_override(item,instance.analysis.source_frames))
        throw std::invalid_argument("Invalid MR Pitch segment correction");
    subtract_support(instance.segment_overrides,note.begin,note.end,
        [parameter](const auto& n){return n.parameter==parameter;});
    instance.segment_overrides.push_back(std::move(item));
}
double manual_center_shift(const PitchInstance& instance,const PitchSegment& note){
    // Weighted source-coordinate baseline of manual shifts, not the current
    // Center setting. Restore masks suppress inherited manual contributions.
    const auto overlap=[](Sample a,Sample b,Sample c,Sample d){
        return std::max<Sample>(0,std::min(b,d)-std::max(a,c));
    };
    double sum{};
    for(const auto& edit:instance.edits){
        if(edit.end<=note.begin)continue;
        if(edit.begin>=note.end)break;
        const auto a=std::max(edit.begin,note.begin),b=std::min(edit.end,note.end);
        auto count=b-a;
        for(const auto& span:instance.segment_overrides){
            if(span.parameter!=Parameter::restore)break;
            if(span.begin>=b)break;
            count-=overlap(a,b,span.begin,span.end);
        }
        sum+=static_cast<double>(count)*edit.semitones;
    }
    for(const auto& span:instance.segment_shifts){
        if(span.end<=note.begin)continue;
        if(span.begin>=note.end)break;
        sum+=static_cast<double>(overlap(note.begin,note.end,span.begin,span.end))*span.semitones;
    }
    return sum/static_cast<double>(note.end-note.begin);
}
void correct_segments(PitchInstance& instance,const NoteSelection& group,
                      const std::optional<PitchCorrection>& correction,const PhraseEdges& edges){
    const auto notes=effective_segments(*group.analysis,instance);
    std::set<std::size_t> selected;
    for(const auto index:group.notes){
        if(index>=notes.size()||!selected.insert(index).second)
            throw std::invalid_argument("Invalid MR Pitch selected segment");
        const auto& note=notes[index];
        if(note.end<=group.expected.source_offset||note.begin>=group.expected.source_offset+group.expected.length)
            throw std::invalid_argument("MR Pitch segment is outside the visible clip");
        if(!correction){
            subtract_support(instance.segment_shifts,note.begin,note.end,[](const auto&){return true;});
            subtract_support(instance.segment_overrides,note.begin,note.end,[](const auto&){return true;});
            if(std::any_of(instance.edits.begin(),instance.edits.end(),affects_audio))
                set_override(instance,note,Parameter::restore);
            continue;
        }
        const auto& c=*correction;
        if(c.center){
            const auto target=group.center_targets.find(index);
            if(target!=group.center_targets.end()||c.mode==TargetMode::chromatic){
                const auto manual=manual_center_shift(instance,note);
                if(target!=group.center_targets.end()&&(target->second<0||target->second>127||
                    std::abs(target->second-note.midi_pitch)>48))
                    throw std::invalid_argument("MR Pitch correction target is outside the note range");
                const auto amount=target==group.center_targets.end()?
                    chromatic_center_offset(note.midi_pitch,manual,*c.center):
                    guided_center_offset(note.midi_pitch,manual,*c.center,target->second);
                if(std::abs(manual+amount)>48.0||note.midi_pitch+manual+amount<0.0||
                    note.midi_pitch+manual+amount>127.0)
                    throw std::invalid_argument("MR Pitch segment center exceeds note range");
                set_override(instance,note,Parameter::center,amount,*c.center);
            }
        }
        if(c.drift)set_override(instance,note,Parameter::drift,*c.drift,note.midi_pitch);
        if(c.modulation)set_override(instance,note,Parameter::modulation,*c.modulation,note.midi_pitch);
        if(c.left_slope&&edges.left&&edges.left->clip==group.expected.id&&edges.left->index==index)
            set_override(instance,note,Parameter::left_slope,*c.left_slope);
        if(c.right_slope&&edges.right&&edges.right->clip==group.expected.id&&edges.right->index==index)
            set_override(instance,note,Parameter::right_slope,*c.right_slope);
        if(const auto curve=group.drawn_curves.find(index);curve!=group.drawn_curves.end())
            set_override(instance,note,Parameter::draw,0.0,0.0,curve->second);
    }
    std::sort(instance.segment_overrides.begin(),instance.segment_overrides.end(),[](const auto& a,const auto& b){
        return a.parameter==b.parameter?a.begin<b.begin:a.parameter<b.parameter;
    });
}
}
namespace {
void apply_tone(PitchInstance& next,const NoteSelection& group,const PitchCorrection& change){
    const auto notes=effective_segments(*group.analysis,next);
    std::set<std::size_t> selected;
    for(const auto i:group.notes){
        if(i>=notes.size()||!selected.insert(i).second||
           timing_output_sample(next.timing,notes[i].end)<=group.expected.source_offset||
           timing_output_sample(next.timing,notes[i].begin)>=group.expected.source_offset+group.expected.length)
            throw std::invalid_argument("Invalid MR Pitch tone selection");
    }
    if(!next.timing.empty()&&(change.restore_timing||change.restore_all)){
        // A shared boundary is a single timing anchor. Never move a neighbour
        // implicitly when the adjacent note was not selected.
        for(auto& anchor:next.timing){
            if(anchor.output==anchor.source)continue;
            const auto at=std::lower_bound(notes.begin(),notes.end(),anchor.source,
                [](const auto& note,Sample s){return note.end<s;});
            bool target=false,other=false;
            for(auto it=at;it!=notes.end()&&it->begin<=anchor.source;++it){
                if(selected.contains(static_cast<std::size_t>(it-notes.begin())))target=true;
                else other=true;
            }
            if(target&&other)throw std::invalid_argument("Select both notes to restore their shared timing boundary");
            if(target)anchor.output=anchor.source;
        }
        if(std::none_of(next.timing.begin(),next.timing.end(),[](auto a){return a.source!=a.output;}))
            next.timing.clear();
        if(!valid_pitch_timing(next.timing,next.analysis.source_frames))
            throw std::invalid_argument("Restored timing would overlap another note");
    }
    if(!change.formant&&!change.level_db&&!change.balance&&!change.restore_all)return;
    // Partition on both the old supports and the selected boundaries. This
    // preserves independent gains after a split followed by a merge.
    std::vector<Sample> edges;
    for(const auto i:selected){edges.push_back(notes[i].begin);edges.push_back(notes[i].end);}
    for(const auto& e:next.tone){edges.push_back(e.range.begin);edges.push_back(e.range.end);}
    std::sort(edges.begin(),edges.end());
    edges.erase(std::unique(edges.begin(),edges.end()),edges.end());
    std::vector<PitchToneEdit> result;
    auto old=next.tone.begin();
    auto note=selected.begin();
    for(std::size_t i=1;i<edges.size();++i){
        const auto start=edges[i-1];
        while(old!=next.tone.end()&&old->range.end<=start)++old;
        while(note!=selected.end()&&notes[*note].end<=start)++note;
        PitchToneEdit edit{};
        if(old!=next.tone.end()&&old->range.begin<=start)edit=*old;
        // Breath edits reference an exact independently detected source span.
        // Changes to neighbouring note boundaries must not split that span:
        // the renderer validates it against the immutable detector result.
        if(edit.breath){
            if(start==edit.range.begin)result.push_back(edit);
            continue;
        }
        edit.range={start,edges[i]};
        if(note!=selected.end()&&notes[*note].begin<=start){
            if(change.restore_all)continue;
            if(change.formant)edit.formant=static_cast<float>(*change.formant);
            if(change.level_db)edit.level_db=static_cast<float>(*change.level_db);
            if(change.balance)edit.balance=static_cast<float>(*change.balance);
        }
        if(!edit.formant&&!edit.level_db&&!edit.balance)continue;
        if(!edit.breath&&!result.empty()&&!result.back().breath&&result.back().range.end==start&&
           result.back().formant==edit.formant&&result.back().level_db==edit.level_db&&
           result.back().balance==edit.balance)result.back().range.end=edit.range.end;
        else result.push_back(edit);
    }
    next.tone=std::move(result);
}
}

void EditSelectedNotes::apply(Project& project) const{
    if(selection_.empty()||(relative_semitones_&&!std::isfinite(*relative_semitones_)))
        throw std::invalid_argument("Invalid MR Pitch group selection or shift");
    const auto valid=[](std::optional<double> value,double low,double high){
        return !value||(std::isfinite(*value)&&*value>=low&&*value<=high);
    };
    if(correction_&&(relative_semitones_||!valid(correction_->center,0,1)||!valid(correction_->drift,0,1)||
        !valid(correction_->formant,-12,12)||!valid(correction_->level_db,-60,24)||!valid(correction_->balance,-1,1)||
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
        if(correction_&&(correction_->formant||correction_->level_db||correction_->balance||
                         correction_->restore_timing||correction_->restore_all)){
            if(!next.segments.empty()&&!group.effective_segment_indices)
                throw std::invalid_argument("MR Pitch tone controls require current segments");
            if(correction_->center||correction_->drift||correction_->modulation||correction_->left_slope||
               correction_->right_slope||!group.drawn_curves.empty())
                throw std::invalid_argument("Conflicting MR Pitch tone and pitch operations");
            apply_tone(next,group,*correction_);
            if(correction_->restore_all){
                Project candidate;
                candidate.clips.push_back(clip);
                EditSelectedNotes{{group},std::nullopt}.apply(candidate);
                const auto& restored=*candidate.clips.front().pitch;
                next.edits=restored.edits;
                next.segment_shifts=restored.segment_shifts;
                next.segment_overrides=restored.segment_overrides;
            }
            SetInstance{clip,std::move(next)}.apply(project);
            continue;
        }
        if(!next.segments.empty()||!next.segment_shifts.empty()||!next.segment_overrides.empty()){
            // Until the tool controls are connected, require the caller to
            // explicitly address the effective segmentation. Do not silently
            // interpret the original-analysis UI's indices as segment indices.
            if(!group.effective_segment_indices)
                throw std::invalid_argument("MR Pitch segmented correction requires segment-aware editing");
            if(relative_semitones_)shift_segments(next,group,*relative_semitones_);
            else correct_segments(next,group,correction_,edges);
            std::vector<PitchSegment> original_notes;
            original_notes.reserve(group.analysis->notes.size());
            for(const auto& note:group.analysis->notes)original_notes.push_back({note.begin,note.end,note.midi_pitch});
            if(!valid_segment_pitch_ranges(next,original_notes))
                throw std::invalid_argument("MR Pitch combined segment shift exceeds note range");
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
