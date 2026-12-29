#include <mrs/desktop.hpp>
#include <mrs/arrangement.hpp>
#include <mrs/automation_clip_ops.hpp>
#include <algorithm>
#include <ranges>
#include <stdexcept>

namespace mrs::desktop {
void Application::poll_clip_updates(){
    std::erase_if(clip_updates_,[&](const auto& handle){
        const auto phase=engine_->transition_phase(handle);
        if(phase==audio::AudioEngine::TransitionPhase::adopted){engine_->acknowledge_transition(handle);return true;}
        return phase==audio::AudioEngine::TransitionPhase::cancelled||phase==audio::AudioEngine::TransitionPhase::acknowledged;
    });
}
std::vector<audio::Voice> Application::prepare_clip_voices(const Project& project){
    return prepare_clip_voices(project,mixer_tracks_,static_cast<std::uint32_t>(device_config_->outputs.size()),false);
}
std::vector<audio::Voice> Application::prepare_clip_voices(const Project& project,std::span<const Id> tracks,std::uint32_t channels,bool strict){
    std::vector<audio::Voice> voices;voices.reserve(project.clips.size());
    for(const auto& clip:project.clips){
        if(clip.midi)continue;
        const auto original=asset(clip.source);
        if(clip.source_offset>original->frames()||audio_source_span(clip)>original->frames()-clip.source_offset)
            throw std::invalid_argument("Clip exceeds source audio");
        auto data=clip_audio(clip,original);
        if(!data){if(strict)throw std::runtime_error("Offline clip audio is not ready");continue;}
        const auto track=std::find(tracks.begin(),tracks.end(),clip.track);
        if(track==tracks.end())throw std::invalid_argument("Missing audio channel");
        audio::Voice voice{data,clip.start,clip_playback_offset(clip),clip.length,{}};
        voice.fade_in=clip.fade_in;voice.fade_out=clip.fade_out;voice.fade_curves=clip.fade_curves;voice.muted=clip.muted;voice.mixer_track=static_cast<std::size_t>(track-tracks.begin());
        const auto gain=clip.source=="mrs:demo-tone"?.15f:1.f;
        const auto outputs=std::min<std::uint32_t>(2,channels);
        if(data->channels==1){for(std::uint32_t out=0;out<outputs;++out)voice.routes.push_back({0,out,gain});}
        else for(std::uint32_t c=0;c<data->channels;++c)voice.routes.push_back({c,c%outputs,gain});
        voices.push_back(std::move(voice));
    }
    return voices;
}
bool Application::drum_playback_changed(const Project& before,const Project& after){
    return !std::ranges::equal(before.tracks,after.tracks,[](const auto& a,const auto& b){
        return a.midi_drum_mode==b.midi_drum_mode&&a.articulations==b.articulations;
    });
}
bool Application::edit_clip_state(const Project& candidate,const ICommand* command,std::optional<bool> history){
    require_not_recording();
    poll_clip_updates();
    const auto& before=*services_.projects->state().project;
    if(performance_plan_||clip_automation::scoped_changed(before,candidate))return false;
    const auto midi=[](const Clip& clip){return clip.midi.has_value();};
    const auto wave=[](const Clip& clip){return !clip.midi;};
    const bool audio_changed=!std::ranges::equal(before.clips|std::views::filter(wave),
                                                  candidate.clips|std::views::filter(wave));
    const bool midi_changed=!std::ranges::equal(before.clips|std::views::filter(midi),
                                                 candidate.clips|std::views::filter(midi)) ||
        drum_playback_changed(before,candidate) ||
        (has_arranged_clip_playback(before) &&
         (before.chords != candidate.chords || before.keys != candidate.keys || before.smart_arrangers != candidate.smart_arrangers));
    if(workspace_==Workspace::live&&midi_changed)return false;
    if(audio_changed&&(!before.ara_bindings.empty()||!candidate.ara_bindings.empty()))return false;
    candidate.validate();
    audio::validate_voice_capacity(candidate.clips);
    // Without a device no engine voice transition checks disk capacity.
    // Apply the same Studio preflight before committing clip-only edits.
    if(!device_&&audio_changed&&workspace_!=Workspace::live)validate_audio_edit_capacity(candidate);
    const auto prior=clip_updates_.empty()?nullptr:clip_updates_.back();
    // MR Pitch commits and their history are stopped-transport edits, not
    // interactive timeline drags. A warm PCM cache may need no worker at all;
    // a queued voice transition would then outlive the "MR Pitch ready"
    // status and block immediate Freeze/Render in Place. Adopt the voices
    // through the existing joined-device transaction instead.
    const auto edit_name=command?command->name():
        (history?services_.projects->history_name(*history):std::string_view{});
    const bool pitch_edit=audio_changed&&!midi_changed&&edit_name.starts_with("MR Pitch ");
    // A prior transition may contain MIDI changes. Do not cancel or discard
    // it here: fall back to the caller's full graph rebuild, which publishes
    // the complete current project with retained inserts.
    if(pitch_edit&&prior)return false;
    bool asynchronous=false;
    std::shared_ptr<audio::AudioEngine::PreparedTransition> plan;
    if(device_){
        const bool playing=engine_->state().playback==PlaybackState::playing;
        if(playing&&workspace_==Workspace::live)return false;
        const auto metrics=engine_->metrics();
        const bool prepare_midi=midi_changed||(prior&&(!metrics.anticipation_active||metrics.mixed_anticipation));
        asynchronous=!pitch_edit&&(prior||playing||!device_config_->process_buffer_frames||metrics.anticipation_active)&&
            engine_->async_clip_transition_available(audio_changed,prepare_midi);
        if(!asynchronous){
            if(playing||midi_changed)return false;
            if(prior)throw std::runtime_error("Clip publication busy; retry edit");
            plan=engine_->prepare_voice_transition(prepare_clip_voices(candidate));
        }else{
            std::optional<audio::AudioEngine::TimingPlan> timing;
            std::optional<std::vector<audio::Voice>> voices;
            if(prepare_midi){const auto enabled=midi_enabled_project(candidate);timing=engine_->prepare_timing(enabled?*enabled:candidate,mixer_tracks_,false,smart_voicing_route(),prelisten_schedule(mixer_tracks_));}
            if(audio_changed)voices=prepare_clip_voices(candidate);
            plan=engine_->prepare_clip_transition(std::move(voices),std::move(timing),prior);
            if(!plan)return false;
        }
    }else if(midi_changed){
        std::vector<Id> tracks;
        for(const auto& track:candidate.tracks)if(track.kind!=TrackKind::midi)tracks.push_back(track.id);
        auto notes=audio::compile_midi_clips(candidate,tracks);
        const auto enabled=midi_enabled_project(candidate);auto events=audio::compile_midi_events(enabled?*enabled:candidate,tracks);
        audio::apply_project_arrangers(candidate,tracks,notes,events);
        if(candidate.smart_arrangers.empty())
            if(const auto* route=smart_voicing_route())audio::append_smart_voicing(candidate,tracks,*route,notes);
    }
    auto transaction=services_.projects->prepare_transaction(command,history);
    if(!transaction)return false;
    if(!device_){transaction->commit();transaction->finish();unsaved_=true;return true;}
    if(asynchronous){
        clip_updates_.push_back(plan);
        transaction->commit();
        if(!engine_->stage_transition(plan,prior)){
            transaction->rollback();
            clip_updates_.pop_back();
            throw std::runtime_error("Clip publication busy; retry edit");
        }
        transaction->finish();
        unsaved_=true;
        return true;
    }
    // Process Buffer owns speculative copies. Quiesce that owner, but keep DSP,
    // PDC, prepared buffers and worker calibration instead of rebuilding them.
    bool swapped=false;
    try{device_->stop();engine_->quiesce();engine_->swap_voice_transition_stopped(plan);swapped=true;
        transaction->commit();device_->start();engine_->acknowledge_transition(plan);
    }catch(...){const auto error=std::current_exception();
        try{device_->stop();engine_->quiesce();if(swapped)engine_->rollback_voice_transition_stopped(plan);transaction->rollback();device_->start();}
        catch(...){transaction->rollback();disconnect();throw std::runtime_error("Clip edit rolled back; audio could not restart");}
        std::rethrow_exception(error);
    }
    transaction->finish();unsaved_=true;return true;
}
bool Application::refresh_clip_audio(const Project& project){
    if(!device_||!project.ara_bindings.empty()||performance_plan_)return false;
    require_not_playing();poll_clip_updates();
    for(const auto& pending:clip_updates_)engine_->cancel_transition(pending);
    poll_clip_updates();
    auto plan=engine_->prepare_voice_transition(prepare_clip_voices(project));
    // Time / Pitch completion is a readiness barrier, not an interactive
    // clip drag. Reuse the existing quiesced transition for actual graph
    // adoption before reporting ready; ordinary clip edits stay asynchronous.
    bool swapped=false;
    try{
        device_->stop();engine_->quiesce();engine_->swap_voice_transition_stopped(plan);swapped=true;
        if(!engine_->acknowledge_transition(plan))throw std::runtime_error("Time / pitch voice publication was not acknowledged");
        device_->start();
    }catch(...){const auto error=std::current_exception();try{device_->stop();engine_->quiesce();if(swapped)engine_->rollback_voice_transition_stopped(plan);device_->start();}catch(...){disconnect();}std::rethrow_exception(error);}
    return true;
}
}
