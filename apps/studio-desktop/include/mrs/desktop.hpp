#pragma once
#include <mrs/ai.hpp>
#include <mrs/ai_query.hpp>
#include <mrs/ai_tools.hpp>
#include <mrs/midi_input.hpp>
#include <mrs/midi_output.hpp>
#include <mrs/persistence.hpp>
#include <mrs/pitch.hpp>
#include <mrs/musical.hpp>
#include <mrs/smart_voicing.hpp>
#include <mrs/device.hpp>
#include <fstream>
#include <stop_token>
#include <set>
#include <mrs/arrangement.hpp>
#include <mrs/clip_render_plan.hpp>
#include <mrs/midi_clips.hpp>
#include <mrs/midi_automation.hpp>
#include <mrs/automation_write.hpp>
#include <mrs/waveform.hpp>
#include <mrs/stretch_cache.hpp>
#include <future>
#include <mrs/recording.hpp>
#include <mrs/wav_resample.hpp>
#ifdef MRS_HAS_ARA
#include <mrs/ara.hpp>
#endif
#include <mrs/midi_recording.hpp>
#include <mrs/project_folders.hpp>
#include <mrs/reverb_library.hpp>
#include <mrs/cab_collection.hpp>
#include <mrs/tone_library.hpp>
#include <mrs/rig.hpp>
#include <mrs/transcription_controller.hpp>
namespace mrs::desktop {
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
class PitchNetProcessor;
#endif
enum class Workspace { arrange, edit, mix, live };
// Studio MIDI editor settings, persisted in the project's optional MQTZ chunk.
struct MidiQuantizePreferences {
    int divisor{16},shape{},swing{},start{100},end{},range{100};
    bool snap{true};
    bool operator==(const MidiQuantizePreferences&) const=default;
};
struct ClipAutomationPreferences {
    bool visible{};
    std::optional<MidiAutomationKey> selected;
    std::map<MidiAutomationKey,std::uint32_t> colors;
    std::set<MidiAutomationKey> disabled; // playback Off; source events remain in the clip
    std::optional<AutomationKey> plugin_selected{};
    std::uint32_t color(MidiAutomationKey key)const{
        const auto at=colors.find(key);return at!=colors.end()?at->second:0x91bbee;
    }
    bool operator==(const ClipAutomationPreferences&)const=default;
};
using ClipAutomationPreferencesMap=std::map<std::string,ClipAutomationPreferences>;
struct AudioRecordingPreview { Clip clip; std::optional<audio::RecordPreview> waveform; };
std::string_view workspace_name(Workspace);
struct DeviceProfile {
    std::string name, device_name;
    std::uint32_t rate{48000}, buffer{128};
    std::vector<int> outputs{0,1};
    int monitor_input{-1};
    std::vector<std::string> output_labels{};
    std::string input_label;
    bool operator==(const DeviceProfile&) const = default;
    void validate() const;
};
DeviceProfile capture_profile(std::string, const audio::DeviceInfo&, const audio::DeviceConfig&);
audio::DeviceConfig resolve_profile(const DeviceProfile&, const audio::DeviceInfo&);
struct Preferences {
    ai::PermissionPolicy ai{};
    audio::ClickSettings click{};
    Workspace workspace{Workspace::arrange};
    std::uint32_t rate{48000}, buffer{128};
    std::vector<int> outputs{0,1};
    int monitor_input{-1}; // -1 disabled; other values are zero-based
    std::string device_name;
    bool reconnect_audio{};
    std::vector<std::string> recent_projects{};
    std::vector<DeviceProfile> profiles{};
    std::uint32_t processing_workers{2};
    std::uint32_t process_buffer_frames{};
    bool operator==(const Preferences&) const = default;
    void validate() const;
};
std::string encode_preferences(const Preferences&);
Preferences decode_preferences(std::string_view);
void remember_project(Preferences&, const std::filesystem::path&);
std::vector<int> parse_outputs(std::string_view); // one-based comma list -> zero-based
class Logger {
public:
    explicit Logger(const std::filesystem::path&);
    void write(std::string_view); // application thread only; never audio callback
private:
    std::ofstream stream_;
};
persistence::ProjectDocument foundation_demo();
// Owns application services ONCE. Every workspace receives these same objects.
// Window/UI state and preferences do not duplicate project/transport/audio state.
class Application {
public:
    explicit Application(std::unique_ptr<IMidiOutputBackend> = {});
    ~Application();
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;
    const Services& services() const { return services_; }
    // One shared MR Pitch session per active project; all Studio workspaces use it.
    std::shared_ptr<pitch::Session> pitch_session() const noexcept { return pitch_session_; }
    std::shared_ptr<processing::GraphStore> graphs() const { return graphs_; }
    MusicalTimeline& musical() { return *musical_; }
    std::shared_ptr<audio::AudioEngine> engine() const { return engine_; }
    Workspace workspace() const { return workspace_; }
    void workspace(Workspace);
    void poll();
    void demo();
    void new_project(std::uint32_t rate = 48000, std::string title = "Untitled");
    // Synchronous control-owner entry point for an exclusive export session.
    // No event-loop pumping/reentrant Application edits from callbacks. The
    // future GUI owns scheduling/cancellation and stages the output file.
    audio::OfflineRenderResult export_master(Sample begin,Sample end,const audio::OfflineRenderCallbacks&,
        OfflineRenderSpeed=OfflineRenderSpeed::fast);
    // Control owner prepares and retains this plan; worker only renders it.
    // Join the worker before finish_master_export (processor destruction and
    // device restart must remain on the control owner).
    class PreparedMasterExport {
    public:
        Sample begin()const noexcept{return begin_;}
        Sample end()const noexcept{return end_;}
        std::uint32_t rate()const noexcept{return config_.sample_rate;}
        audio::OfflineRenderResult render(const audio::OfflineRenderCallbacks&);
        // IDs are captured in request order from the immutable project snapshot.
        const std::vector<Id>& stem_tracks()const noexcept{return stem_ids_;}
        // Sink index is the position in stem_tracks(), not a mixer index.
        audio::OfflineRenderResult render_stems(const audio::OfflineStemRenderCallbacks&);
        // Worker-only convenience: publish a new folder with all selected PCM24
        // files in stem_tracks() order. Finish the plan on the control owner.
        audio::StemWavExportResult export_stem_wavs(const std::filesystem::path&,
                                                   const audio::WavExportCallbacks& = {});
    private:
        friend class Application;
        audio::RenderConfig config_{};
        audio::RenderGraph graph_;
        OfflineRenderSpeed speed_{OfflineRenderSpeed::fast};
        Sample begin_{},end_{};
        std::vector<Id> stem_ids_;
        std::vector<std::size_t> stem_indices_;
        std::atomic<bool> used_{};
    };
    std::shared_ptr<PreparedMasterExport> prepare_master_export(Sample begin,Sample end,
        OfflineRenderSpeed=OfflineRenderSpeed::fast);
    // Same exclusive export session/finish contract. Reject empty or
    // unsupported selections before stopping the device.
    std::shared_ptr<PreparedMasterExport> prepare_stem_export(Sample begin,Sample end,std::span<const Id> tracks,
        OfflineRenderSpeed=OfflineRenderSpeed::fast);
    void finish_master_export(const std::shared_ptr<PreparedMasterExport>&);
    // Render selected audio clips into a permanent project WAV without track or master processing.
    class PreparedClipRender {
    public:
        ~PreparedClipRender();
        audio::WavExportResult render(const audio::WavExportCallbacks& = {});
        Id rendered_clip()const noexcept{return rendered_;}
        std::uint32_t channels()const noexcept{return channels_;}
    private:
        friend class Application;
        std::shared_ptr<PreparedMasterExport> offline_;
        ClipRenderSelection selection_;
        std::shared_ptr<const Project> project_;
        std::filesystem::path directory_,file_;
        Id rendered_;
        std::uint32_t channels_{2};
        bool completed_{},keep_file_{};
    };
    std::shared_ptr<PreparedClipRender> prepare_clip_render(std::span<const Id>,OfflineRenderSpeed=OfflineRenderSpeed::fast);
    void finish_clip_render(const std::shared_ptr<PreparedClipRender>&,bool publish);
    bool export_active()const noexcept{return static_cast<bool>(active_export_)||static_cast<bool>(active_freeze_batch_);}
    class PreparedInstrumentFreeze {
    public:
        ~PreparedInstrumentFreeze();
        audio::WavExportResult render(const audio::WavExportCallbacks& = {});
        FreezeMode mode() const noexcept { return mode_; }
        Id track() const noexcept { return track_; }
        bool completed() const noexcept { return completed_; }
        // Read on the control owner only after render has returned / joined.
        bool tail_not_silent() const noexcept { return tail_not_silent_; }
    private:
        friend class Application;
        std::shared_ptr<PreparedMasterExport> offline_;
        std::shared_ptr<const Project> project_;
        std::uint64_t graph_revision_{};
        std::filesystem::path directory_, file_;
        Id track_;
        std::vector<NativeInsert> inserts_;
        FreezeMode mode_{FreezeMode::instrument_only};
        Sample start_{},length_{};
        bool completed_{}, keep_file_{}, check_tail_{}, tail_not_silent_{};
    };
    // Prepare/finish on the control owner; join render before calling finish.
    std::shared_ptr<PreparedInstrumentFreeze> prepare_instrument_freeze(const Id&,FreezeMode=FreezeMode::instrument_only,
        OfflineRenderSpeed=OfflineRenderSpeed::fast);
    void finish_instrument_freeze(const std::shared_ptr<PreparedInstrumentFreeze>&,bool publish);
    // Grouping Freeze across the current track selection: every track is
    // prepared and rendered first; publish commits all of them as ONE edit.
    // Cancellation or a failed render discards every staged plan, so the
    // project never keeps a partially frozen selection.
    class PreparedFreezeBatch {
    public:
        std::size_t size() const noexcept { return plans_.size(); }
        Id track(std::size_t) const;
        std::string_view track_name(std::size_t) const;
        // Worker-only: render one staged track; the plan is immutable.
        audio::WavExportResult render(std::size_t,const audio::WavExportCallbacks& = {});
        // Read on the control owner after the worker has joined.
        bool completed() const noexcept;
        bool tail_not_silent() const noexcept;
    private:
        friend class Application;
        std::vector<std::shared_ptr<PreparedInstrumentFreeze>> plans_;
        std::shared_ptr<const Project> project_;
        std::uint64_t graph_revision_{};
    };
    std::shared_ptr<PreparedFreezeBatch> prepare_freeze_batch(const std::vector<Id>&,FreezeMode=FreezeMode::instrument_only,
        OfflineRenderSpeed=OfflineRenderSpeed::fast);
    void finish_freeze_batch(const std::shared_ptr<PreparedFreezeBatch>&,bool publish);
    void unfreeze_instrument(const Id&);
    audio::WavExportResult export_wav(const std::filesystem::path&,Sample begin,Sample end,
                                     const audio::WavExportCallbacks& = {}, OfflineRenderSpeed=OfflineRenderSpeed::fast);
    audio::Mp3ExportResult export_mp3(const std::filesystem::path&,Sample begin,Sample end,
                                     const audio::WavExportCallbacks& = {}, OfflineRenderSpeed=OfflineRenderSpeed::fast);
    Id add_audio_track(std::string name);
    Id add_instrument_track(std::string name);
    Id add_instrument_track(std::string name, NativeInsert instrument);
    void set_midi_input(const Id&,std::string port,int channel=-1,bool monitor=true);
    // Control-thread projection of show-owned channels. Unchanged hosted
    // processors retain their identity; the entire graph/model edit rolls back.
    void update_live_channels(const std::vector<Id>& owned, std::vector<Track> channels,bool explicit_parameters=false);
    void set_midi_output(const Id&,std::string port,int channel=-1);
    void set_articulation_map(const Id&,std::optional<ArticulationMap>);
    struct ArticulationEdit { Id clip; std::vector<ArticulationEvent> events; };
    void edit_track_articulations(const Id& track,std::vector<ArticulationEdit>,int lanes=0,
                                  std::optional<std::vector<std::string>> names=std::nullopt);
    void set_articulations(const Id&,std::vector<ArticulationEvent>,int lanes=0);
    void set_track_drum_map(const Id&, std::optional<DrumMapBinding>);
    void set_track_midi_drum_mode(const Id&, bool active);
    void set_track_midi_note_color_mode(const Id&, MidiNoteColorMode);
    std::string midi_output_status(const Id&) const;
    void reconnect_midi();
    std::bitset<128> held_chord_notes(const Id& instrument) const;
    void set_midi_control(const Id&,MidiControl);
    bool accepts_control_cc(const Id&,const Id&)const;
    void learn_control(const Id&,const AutomationKey&);
    bool learning_control(const Id&,const AutomationKey&)const;
    void receive_control(const ControlCc&);
    void poll_controls();
    std::string midi_status(const Id&) const;
    bool audition_note(const Id& track,int pitch,int velocity,int channel=0,bool on=true,unsigned release_ms=0);
    bool preview_riff(const Id&,MidiClip,const std::optional<ArticulationMap>&,audio::RiffPreviewOptions options={});
    void stop_riff_preview() noexcept{engine_->stop_riff_preview();}
    bool riff_preview_playing() const noexcept{return engine_->riff_preview_playing();}
    audio::RiffPreviewState riff_preview_state() const noexcept{return engine_->riff_preview_state();}
    Id import_riff_clip(const Id&,Tick,std::string,MidiClip,const std::optional<ArticulationMap>&);
    processing::ArticulationKeys instrument_articulation_keys(const Id& track) const;
    int take_instrument_output_note(const Id& track);
    std::uint64_t live_note_activity(const Id& track) const noexcept;
    void midi_panic() noexcept {engine_->midi_panic();external_midi_->panic();}
    Id add_bus(std::string name);
    Id create_track_folder(std::string name,const std::vector<Id>& tracks);
    void move_tracks_to_folder(const std::vector<Id>&,std::optional<Id>);
    void update_track_folder(const Id&,std::string name,bool collapsed);
    void remove_track_folder(const Id&);
    void link_folder_bus(const Id&,std::optional<Id>,bool create=false);
    Id add_fx_channel(std::string name);
    Id add_return_send(const Id& source, std::string name);
    void set_track_output(const Id&, std::optional<Id>);
    void set_track_sends(const Id&, std::vector<Track::Send>);
    void set_send_gain(const Id&, std::size_t, float);
    void set_send_bypassed(const Id&, std::size_t, bool);
    void set_track_input(const Id&, int, bool stereo = false);
    void set_track_monitoring(const Id&, bool);
    bool stereo_track(const Id&) const;
    void set_track_armed(const Id&, bool);
    bool track_armed(const Id&) const;
    const std::vector<Id>& armed_tracks() const { return armed_tracks_; }
    std::vector<std::string> input_names();
    std::vector<std::string> output_names() const;
    std::vector<int> active_outputs() const;
    void set_hardware_output(std::optional<Id>, std::vector<int>);
    void set_live_hardware_output(const Id&, std::vector<int>);
    void remove_track(const Id&);
    void remove_tracks(std::vector<Id>);
    void reorder_track(const Id&, std::size_t index);
    void import_wavs(const std::vector<std::filesystem::path>&,std::optional<Id> target={},Sample start=0);
    // UI uses background preparation; command/model publication stays on poll().
    using AudioDecoder=std::function<void(const std::filesystem::path&,const std::filesystem::path&,std::stop_token)>;
    void queue_wav_import(const std::vector<std::filesystem::path>&,std::optional<Id> target={},Sample start=0,AudioDecoder decode=nullptr,std::optional<VideoRegion> camera={});
    void cancel_wav_import();
    struct WavImportStatus {bool busy{};float progress{};std::uint64_t revision{};std::string message;};
    WavImportStatus wav_import_status() const;
    // Non-RT, bounded performance media preparation; independent of active project revision.
    struct PlaybackPreparation;
    struct PlaybackRegion { Id id; Sample start{}, length{1}, offset{}; bool legacy_silent_tail{}; };
    struct PlaybackStem { Track::Mix mix; std::vector<int> outputs; double begin{}, end{-1}; std::optional<std::vector<PlaybackRegion>> regions{}; };
    struct PlaybackLayout { TimeMap time; std::vector<Chord> chords; std::vector<ArrangerSection> sections;
        std::vector<PlaybackStem> stems; audio::ClickSettings click;
        std::optional<PerformancePlan> performance{}; std::uint64_t token{}; bool extend_to_audio{};
        Sample musical_end{}; // authored Sections/Chords survive an implicit audio-derived end
        // #300/#302: control-thread-only persistent channels; no concurrent staging graph owns these processors.
        std::vector<Id> live_tracks{}; };
    std::shared_ptr<PlaybackPreparation> prepare_playback(const std::vector<std::filesystem::path>&);
    WavImportStatus playback_preparation(const std::shared_ptr<PlaybackPreparation>&);
    void cancel_playback(const std::shared_ptr<PlaybackPreparation>&);
    std::vector<std::pair<std::uintmax_t,std::filesystem::file_time_type>> playback_stamps(const std::shared_ptr<PlaybackPreparation>&) const;
    void activate_playback(const std::shared_ptr<PlaybackPreparation>&, const PlaybackLayout&);
    void stage_playback(const std::shared_ptr<PlaybackPreparation>&, const PlaybackLayout&,std::uint64_t expected);
    bool cancel_staged_playback();
    std::uint64_t staged_playback_token() const {return staged_playback_?staged_playback_->token:0;}
    std::uint64_t playback_token() const {return performance_token_;}
    void poll_playback_transition(){poll_staged_playback();}
    void set_performance_plan(PerformancePlan);
    const std::vector<Clip>& playback_sources() const;
    void set_playback_regions(const std::vector<PlaybackStem>&);
    void validate_playback_regions(const std::vector<PlaybackStem>&);

    std::vector<Id> import_midi(const std::vector<std::filesystem::path>&,std::optional<Id> target={},Tick start=0,bool follow_tempo=false);
    void set_midi_source_tempo(const Id&,double bpm);
    // Control thread only; background processing does not publish a Project edit.
    void queue_transcription(Id clip,transcription::ModelStore,transcription::Request engine_settings);
    void cancel_transcription();
    transcription::JobStatus transcription_status() const;
    const transcription::Result* transcription_preview() const;
    std::vector<Id> place_transcription(const std::optional<std::vector<std::string>>& roles = {},bool original_timing = false);
    bool history_preserves_plugins(bool redo) const;
    bool history_changes_only_inputs(bool redo) const; // permits frontend editor retention before Undo/Redo
    bool undo(); bool redo();
    void move_clip(const Id&, const Id& track, Sample start);
    void trim_clip(const Id&, Sample start, Sample end);
    Id split_clip(const Id&, Sample position);
    std::vector<Id> split_clips(std::vector<Id>,Sample position);
    void trim_clips(const std::vector<Clip>& expected,Sample delta,bool left);
    void toggle_clip_mute(std::vector<Id>);
    void set_clip_colors(std::vector<Id>,std::optional<std::uint32_t>);
    void rename_clips(std::vector<Id>,std::string base);
    void set_clip_fades(const Clip& expected,Sample fade_in,Sample fade_out,std::optional<FadeCurves> curves={});
    void split_sections(const std::vector<ArrangerSection>&,Tick);
    void split_chords(const std::vector<Chord>&,Tick);
    void remove_clip(const Id&);
    void remove_clips(std::vector<Id>);
    void move_clips(std::vector<Id>,Sample delta,int track_delta=0);
    void set_clip_smart_arranger_enabled(const Id&,bool);
    void set_riff_source_chords(const Id&,std::vector<SourceChordMarker>);
    void set_clip_riff_adapt_enabled(const Id&,bool);
    static bool riff_adapt_eligible(const Project&,const Clip&);
    void toggle_clip_riff_adapt(std::vector<Id>);
    void set_clips_riff_adapt_enabled(std::vector<Id>,bool);
    void apply_clip_riff_adapt(const Id&);
    std::vector<MidiNote> adapted_riff_notes(const Id&) const;
    Id create_midi_clip(const Id& track,Tick start,Tick length=4*ppq);
    void edit_midi_notes(const Id&,std::vector<Id>,const NoteEdit&);
    void set_midi_events(const Id&,std::vector<MidiChannelEvent>);
    void set_midi_notes(const Id&,std::vector<MidiNote>);
    // One edit/Undo entry for a UI selection spanning MIDI clips. Each target
    // carries its exact gesture baseline, so a stale target aborts the whole edit.
    struct MidiNoteBatchEdit { Clip before; std::vector<MidiNote> notes; bool preserve_tessitura{}; };
    void set_midi_notes_batch(std::vector<MidiNoteBatchEdit>);
    // Transient Studio playback route. The source clip keeps its own melody.
    void set_smart_voicing_preview(std::optional<audio::SmartVoicingRoute>);
    struct LiveArrangerPreview {
        Id source_track;
        std::array<std::optional<Id>,4> destinations;
        audio::DirectMidiDistribution distribution{};
        std::optional<audio::SmartVoicingSettings> melody{};
    };
    void set_live_arranger_preview(std::optional<LiveArrangerPreview>);
    void set_smart_arranger(SmartArranger);
    int prelisten_division(const Id&) const;
    double prelisten_ticks(const Id&) const;
    std::vector<double> prelisten_schedule(std::span<const Id>) const;
    double track_prelisten(const Id&) const;
    void set_track_prelisten(const Id&,double percent,int division=0);
    bool bass_record_degrees(const Id&) const;
    void set_bass_record_degrees(const Id&,bool);
    void set_smart_arranger_bass_options(const Id&,bool chromatic,int tessitura);
    void select_smart_voicing_main(const Id& owner, std::optional<Id> lead);
    bool set_smart_voicing_settings(const Id&, SmartVoicingSettings);
    void remove_smart_arranger(const Id&);
    void set_track_arranger_part(const Id&, std::optional<ArrangerPartSource>);
    Id duplicate_arranger_tracks(const Id& track_or_folder);
    MidiQuantizePreferences midi_quantize_preferences() const;
    void set_midi_quantize_preferences(MidiQuantizePreferences);
    ClipAutomationPreferencesMap clip_automation_preferences()const;
    void set_clip_automation_preferences(const Id&,ClipAutomationPreferences);
    AutomationMode midi_automation_mode(const Id&,MidiAutomationKey,std::optional<bool> known_off={}) const;
    void set_midi_automation_mode(const Id&,MidiAutomationKey,AutomationMode);
    std::optional<Project> midi_enabled_project(const Project&) const; // filter Off lanes for playback/export, never change source
    std::optional<MidiClip> midi_controller_preview(const Id&) const;
    Id duplicate_clip(const Id&);
    std::vector<Id> duplicate_clips_at_ticks(std::vector<Id>,Tick delta);
#ifdef MRS_HAS_ARA
    void attach_ara_source(const std::string& source,const std::string& module,const std::string& class_id);
    void detach_ara_source(const std::string& source);
    void relink_ara_source(const std::string&,const std::string&,const std::string&);
    void retry_ara_source(const std::string&);
    void relink_ara_media(const std::string&,const std::filesystem::path&);
    void refresh_ara(bool force=true);
    std::optional<std::uint64_t> ara_pending_revision() const;
    std::string ara_status(const std::string& source) const;
    std::string ara_document_key(const std::string& source) const;
    std::vector<ara::ClipCache> ara_caches() const;
    void bypass_ara_source(const std::string&,bool);
    bool ara_bypassed(const std::string&) const;
    bool poll_ara();
    bool open_ara_editor(const std::string&,const Id&,void*,int&,int&);
    bool resize_ara_editor(const std::string&,int&,int&);
    void close_ara_editor(const std::string&);
    void close_ara_editors();
    void select_ara_clip(const std::string&,const Id&);
    void set_ara_preparation(std::shared_ptr<std::atomic<bool>>,std::function<void()>);
#endif
    Id merge_midi_clips(std::vector<Id>);
    Id copy_clip_range(const Clip&,Sample offset,Sample length,Sample destination,int track_delta);
    std::vector<Id> copy_clips(std::vector<Id>,Sample delta,int track_delta=0);
    void set_time_map(TimeMap);
    void edit_project_tempos(const TimeMap&,std::vector<TempoPoint>,bool follow=false);
    void set_project_key(std::optional<ProjectKey>);
    void set_keys(const std::vector<KeyPoint>&,std::vector<KeyPoint>);
    void set_musical_data(TimeMap,std::vector<Chord>,std::vector<ArrangerSection>,std::vector<Marker> = {});
    void set_meters(const TimeMap& expected,std::vector<MeterPoint>);
    void set_tempos(const TimeMap& expected,std::vector<TempoPoint>);
    std::vector<Id> transform_sections(const std::vector<ArrangerSection>&,Tick delta,bool copy);
    void remove_sections(const std::vector<ArrangerSection>&);
    Id copy_section(const ArrangerSection& expected,Tick start);
    Id add_section(std::string,Tick,Tick,std::uint32_t color=0x4056D6);
    void update_section(const ArrangerSection& expected,ArrangerSection);
    void set_section_colors(const std::vector<ArrangerSection>& expected,std::uint32_t);
    void remove_section(const ArrangerSection& expected);
    Id add_chord(std::string symbol, Tick start, Tick end, std::optional<ChordHarmony> harmony = {},
                 std::optional<std::uint32_t> color = {});
    void update_chord(const Chord& expected, Chord value);
    void set_chord_colors(const std::vector<Chord>& expected,std::optional<std::uint32_t>);
    void remove_chord(const Chord& expected);
    std::vector<Id> transform_chords(const std::vector<Chord>&,Tick delta,bool copy);
    void remove_chords(const std::vector<Chord>&);
    std::vector<Id> transform_markers(const std::vector<Marker>&,Tick delta,bool copy);
    void remove_markers(const std::vector<Marker>&);
    Id copy_chord(const Chord& expected, Tick start);
    void set_video(std::vector<VideoRegion>);
    Id add_marker(std::string name, Tick tick, MarkerKind kind = MarkerKind::generic);
    void update_marker(const Marker& expected, Marker value);
    void remove_marker(const Marker& expected);
    Sample source_frames(const Id&);
    void prepare_waveforms();
    const audio::Waveform* waveform(std::string_view source) const;
    const audio::Waveform* clip_waveform(const Clip&) const;
    Sample clip_playback_offset(const Clip&) const;
    void set_track_stretch_backend(const Id&,stretch::Backend);
    stretch::Backend clip_stretch_backend(const Clip&) const;
    void set_clip_stretch(const Id&,stretch::Parameters,bool reset=false,StretchAnchor anchor=StretchAnchor::start);
    struct StretchStatus {bool busy{};float progress{};std::string message;std::uint64_t revision{};};
    StretchStatus stretch_status() const;
    // Studio export readiness, control owner only. Nonblocking: advances
    // existing preparation/publication without pumping UI events.
    bool pitch_export_ready();
    // 0 = Auto; independent of real-time audio processing workers.
    void set_stretch_workers(unsigned workers);
    static unsigned stretch_worker_limit(unsigned requested,unsigned hardware) noexcept;
    void retry_stretch();
    void cancel_stretch();
    void open_project(const std::filesystem::path&);
    void import_wav(const std::filesystem::path&);
    void save_project(const std::filesystem::path&);
    // Create a sibling version without writing the current document. The UI then opens it normally.
    std::filesystem::path create_project_version(const std::filesystem::path& name);
    bool dirty() const;
    const std::filesystem::path& path() const { return path_; }
    persistence::ProjectDocument snapshot() const;
    // NON-RT: workers use immutable copies of these file paths. No graph access.
    std::filesystem::path source_file(const std::string&) const;
    // Resolve a file-backed audio clip on the control thread; hash/verify it on a worker.
    std::filesystem::path pitch_source_file(const Id&) const;
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    // Stage 3: create/refresh a PitchNet analysis instance and expose its immutable analysis.
    void prepare_pitch(const Id&);
    void set_pitch_instance(const Id&,std::optional<PitchInstance>);
    // One control-thread commit for an explicit multi-clip selection. The
    // originating session and exact clip baselines must still be current.
    // Called on gesture commit, never from mouse move or the audio callback.
    void edit_pitch_notes(const std::shared_ptr<pitch::Session>& expected_session,
        const std::vector<Id>& editable_clips,std::vector<pitch::NoteSelection> selection,
        std::optional<double> relative_semitones,std::optional<pitch::PitchCorrection> correction={});
    void resegment_pitch_note(const std::shared_ptr<pitch::Session>& expected_session,
        const std::vector<Id>& editable_clips,const Clip& expected,
        std::shared_ptr<const pitch::Analysis>,std::size_t index,std::optional<Sample> cut);
    void move_pitch_timing(const std::shared_ptr<pitch::Session>&,
        const std::vector<Id>&,const Clip&,std::shared_ptr<const pitch::Analysis>,
        std::vector<pitch::TimingBoundary>,Sample delta);
    std::uint64_t audition_pitch_correction(const std::shared_ptr<pitch::Session>&,
        const pitch::NoteSelection&,pitch::PitchCorrection);
    std::shared_ptr<const pitch::Analysis> pitch_analysis(const Id&) const;
    // Source coordinates, exclusive end. A transient shift applies only to
    // this note and never publishes to ProjectStore or the playback graph.
    std::uint64_t audition_pitch(const std::shared_ptr<pitch::Session>&,const Clip&,Sample,Sample,
        std::optional<std::pair<std::size_t,double>> shift=std::nullopt,bool afterDrag=false);
#endif
    std::shared_ptr<const audio::AudioData> source_lifetime(const std::string&) const;
    std::shared_ptr<void> separation_media_guard() const;
    void keep_separation(const Clip& expected,SeparationResult,std::shared_ptr<void> media);
    void remove_separation(const Id&);
    void place_separation(const SeparationResult& expected,
        std::vector<std::shared_ptr<const audio::AudioData>> prepared);
    // AI foundation: application thread only, shared by all workspaces.
    ai::ContextResult ai_context(ai::Selection = {}) const;
    const ai::PermissionPolicy& ai_permissions() const {require_ai_owner();return ai_permissions_;}
    void set_ai_permissions(ai::PermissionPolicy);
    struct AraToolPlugin {std::string module,class_id,name,version;bool operator==(const AraToolPlugin&)const=default;};
    void set_ai_ara_catalog(std::vector<AraToolPlugin>);
    void set_ai_ara_editor_handler(std::function<void(Id)>,std::function<void(Id)> close = {});
    void set_ai_selection(ai::Selection);
    ai::PreparedTool ai_propose(const ai::ToolCall&,std::shared_ptr<const ai::Snapshot>);
    ai::Decision ai_apply(const std::shared_ptr<const ai::ToolPlan>&);
    ai::PreviewResult ai_preview(const std::vector<std::shared_ptr<const ai::ToolPlan>>&);
    ai::PreviewResult ai_rebuild_preview(const std::shared_ptr<ai::Preview>&);
    ai::Decision ai_preview_status(const std::shared_ptr<ai::Preview>&);
    ai::Decision ai_accept_preview(const std::shared_ptr<ai::Preview>&);
    void ai_reject_preview(const std::shared_ptr<ai::Preview>&);
    ai::Page ai_tool_query(const ai::ToolCall&,std::shared_ptr<const ai::Snapshot>) const;
    ai::ViewResult ai_read_view(ai::Selection = {}) const;
    ai::Page ai_query(const ai::ContextKey&,const ai::Query&,ai::Selection = {},ai::ReadPolicy = {}) const;
    ai::SnapshotResult ai_snapshot(const ai::ContextKey&,const std::vector<ai::Query>&,
        ai::Selection = {},ai::SnapshotBudget = {},ai::ReadPolicy = {}) const;
    ai::Submitted request_ai(ai::Request, ai::Task);
    struct AnalysisSource {Id clip; Sample offset{},length{};std::shared_ptr<const audio::AudioData> data;};
    std::vector<AnalysisSource> ai_analysis_sources() const;
    bool cancel_ai(std::uint64_t);
    std::optional<ai::Result> take_ai_result();
    void rename_track(const Id&, std::string);
    void set_track_color(const Id&,std::optional<std::uint32_t>);
    void set_track_mix(const Id&, Track::Mix);
    void set_clip_plugin_automation(const Id&, TrackAutomationLane);
    AutomationMode clip_plugin_automation_mode(const Id&,const AutomationKey&) const;
    void set_clip_plugin_automation_mode(const Id&,const AutomationKey&,AutomationMode);
    std::optional<TrackAutomationLane> clip_plugin_automation_preview(const Id&,const AutomationKey&)const;
    void learn_clip_plugin_automation(const Id&,const AutomationKey&);
    std::string temporary_clip_plugin_cc_label(const Id&,const AutomationKey&) const;
    void set_track_automation(const Id&, TrackAutomationLane);
    AutomationMode automation_mode(const Id&,const AutomationKey&) const;
    void set_automation_mode(const Id&,const AutomationKey&,AutomationMode);
    bool write_automation_value(const Id&,const AutomationKey&,float,bool commit);
    void release_automation_touch(const Id&,const AutomationKey&);
    float automation_control_value(const Id&,const AutomationKey&)const;
    void set_automation_control(const Id&,const AutomationKey&,float value,bool commit);
    void learn_track_automation(const Id&,const AutomationKey&);
    void learn_midi_automation(const Id&,MidiAutomationKey);
    void clear_temporary_cc();
    std::string temporary_cc_label(const Id&,const AutomationKey&)const;
    std::string temporary_cc_label(const Id&,MidiAutomationKey)const;
    std::optional<float> automation_write_value(const Id&,const AutomationKey&) const noexcept;
    std::optional<TrackAutomationLane> automation_write_lane(const Id&,const AutomationKey&) const;
    void set_track_automation_expanded(const Id&,bool);
    void set_track_automation_view(const Id&,AutomationKey,bool visible,int height,std::uint32_t steps=0);
    std::optional<AutomationKey> last_touched(const Id&) const;
    void set_master_gain(float);
    void set_inserts(std::optional<Id>, std::vector<NativeInsert>);
    std::shared_ptr<audio::CabCollection> cab_library() const {return cab_library_;}
    void set_cab_root(std::filesystem::path,std::string manifest={});
    bool model_load_pending(std::optional<Id>,const Id&)const;
    std::array<float,2> rig_levels(std::optional<Id>,const Id&) const;
    void select_rig_preset(std::optional<Id>,const Id&,const RigPreset&);
    void select_tone_model(std::optional<Id>,const Id&,const audio::ToneModel&,const audio::SourceAsset&);
    void map_cab_assets(std::optional<Id>,const Id&,const std::vector<std::string>&,
        const std::map<std::string,std::string>&,std::string rate_suffix={});
    std::shared_ptr<audio::ReverbLibrary> reverb_library() const {return reverb_library_;}
    void set_reverb_root(std::filesystem::path);
    std::shared_ptr<audio::ReverbLoader> reverb_loader(std::optional<Id>,const Id&,bool ensure=false);
    void load_insert_preset(std::optional<Id>,NativeInsert);
    void name_insert_preset(std::optional<Id>,const Id&,std::string);
    void preview_inserts(std::optional<Id>, const std::vector<NativeInsert>&);
    void cancel_insert_preview();
    // Stopped settings transaction; never rebuilds the insert graph.
    void apply_insert_settings(std::optional<Id>,const std::vector<NativeInsert>&);
    std::vector<NativeInsert> insert_parameter_settings(std::optional<Id>) const;
    void apply_insert_parameters(std::optional<Id>,const std::vector<NativeInsert>&);
    // #375: parameter-only changes are bounded updates of the live instance.
    // Returns false when the prepared graph rejects the batch (retry safely).
    bool apply_insert_parameters_live(std::optional<Id>,const std::vector<NativeInsert>&);
    // #375: instantiate/warm a complete chain on the control thread, then hand
    // it to the device callback at the next block boundary.
    std::shared_ptr<processing::PreparedGraph> prepare_insert_graph(
        std::optional<Id>,const std::vector<NativeInsert>&,bool explicitParameters=false);
    // Live can prepare a saved instrument before its mixer track exists.
    std::shared_ptr<processing::PreparedGraph> prepare_live_instrument_graph(
        const std::vector<NativeInsert>&,bool explicitParameters);
    std::optional<processing::ProcessConfig> live_instrument_graph_config() const;
    std::uint64_t audio_device_generation() const { return audio_device_generation_; }
    struct LiveInsertGraphRequest {
        std::optional<Id> track;
        std::shared_ptr<processing::PreparedGraph> graph;
        // A pooled instrument needs a matching runtime model for capture and
        // subsequent Playback installs. Legacy insert handoffs stay transient.
        const std::vector<NativeInsert>* instrument_inserts{};
        float instrument_gain{1.f};
        bool instrument_bypass{};
    };
    bool stage_insert_graphs_live(const std::vector<LiveInsertGraphRequest>&);
    enum class LiveInsertSwitchState {none,pending,applied,failed};
    LiveInsertSwitchState live_insert_switch_state() const;
    void poll_live_insert_switch();
    void cancel_live_insert_switch();
    std::uint64_t insert_runtime_identity(std::optional<Id>) const;
    void set_live_instrument_output(const Id&,float,bool bypass);
    std::shared_ptr<processing::PreparedGraph> live_instrument_graph(const Id&) const;
    std::uint64_t insert_generation() const {return insert_generation_;}
    std::uint64_t plugin_edit_revision() const {return plugin_edit_revision_;}
    std::uint64_t processing_recovery_count() const {return processing_recovery_count_;}
    struct ProcessingFaultReport {std::uint64_t sequence{},worker_timeouts{};bool plugin_failed{};};
    ProcessingFaultReport processing_fault_report() const noexcept {return processing_fault_report_;}
    void transfer_insert(std::optional<Id> source,const Id& slot,std::optional<Id> destination,std::size_t boundary,bool move);
    bool open_plugin_editor(std::optional<Id>,const Id&,void*,int&,int&);
    void close_plugin_editors();
    void close_plugin_editor(std::optional<Id>,const Id&);
    bool plugin_failed() const;
    std::uint32_t plugin_latency(std::optional<Id>,const Id&) const;
    std::vector<processing::ParameterInfo> plugin_parameters(std::optional<Id>,const Id&) const;
    void set_plugin_parameter(std::optional<Id>,const Id&,std::uint32_t,float);
    NativeInsert capture_insert(std::optional<Id>,const Id&);
    bool preview_mix(std::optional<Id>, Track::Mix, float master_gain);
    bool preview_mixes(const std::vector<std::pair<Id, Track::Mix>>&, float master_gain);
    bool preview_send_gain(const Id& source,const Id& bus,float gain);
    void cancel_mix_preview();
    void connect(std::unique_ptr<audio::IAudioDevice>, audio::DeviceConfig);
    void disconnect();
    audio::DeviceStatus device_status();
    bool audio_running();
    const std::string& waveform_error() const { return waveform_error_; }
    const std::string& audio_name() const { return audio_name_; }
    void play(); void pause(); void stop(); void seek(Sample);
    // Preview never uses a second ASIO device or manipulates project transport.
    // Unavailable/offline/recording state returns false without side effects.
    bool play_library_preview(const std::filesystem::path&,double fraction=0);
    void stop_library_preview() noexcept;
    audio::AudioEngine::LibraryPreviewState library_preview_state() const noexcept;
    void arm_track(std::optional<Id>);
    const std::optional<Id>& armed_track() const { return armed_; }
    void start_recording(const std::filesystem::path& destination);
    // Control thread: managed Media destination; an unsaved session gets its own project.
    void start_project_recording(const std::filesystem::path& projects_folder);
    bool stop_recording();
    void set_click_settings(audio::ClickSettings);
    audio::ClickSettings click_settings() const {return click_settings_;}
    bool recording() const { return static_cast<bool>(recording_)||!midi_captures_.empty(); }
    audio::RecordStatus recording_status() const;
    std::vector<Clip> midi_recording_preview() const;
    std::vector<AudioRecordingPreview> audio_recording_preview() const;
    Sample recording_start() const { return recording()?recording_visible_start_:0; }
    const std::string& recording_error() const { return recording_error_; }
    const std::string& recording_stop_report() const { return recording_stop_report_; }
    const std::vector<std::filesystem::path>& last_takes() const { return last_takes_; }
    const std::filesystem::path& last_take() const { return last_take_; }
    void monitoring(bool);
    bool monitoring() const { return monitoring_; }
    bool has_input() const { return device_config_ && !device_config_->inputs.empty(); }
private:
    void prepare_transport_play(bool joint_riff_start);
    const std::thread::id ai_owner_{std::this_thread::get_id()};
    Id ai_session_;
    std::unique_ptr<ai::Worker> ai_worker_; // lazy, no thread/network when unused
    ai::PermissionPolicy ai_permissions_;
    std::shared_ptr<std::atomic<std::uint64_t>> ai_permission_revision_{std::make_shared<std::atomic<std::uint64_t>>(1)};
    struct AiReceipt {ai::ContextKey key;std::uint64_t policy;std::weak_ptr<const ai::Snapshot> snapshot;ai::Selection selection;};
    std::map<std::uint64_t,AiReceipt> ai_receipts_;
    std::map<std::string,std::shared_ptr<const ai::ToolPlan>> ai_operations_;
    std::vector<std::shared_ptr<ai::Preview>> ai_previews_;
    std::set<std::pair<std::uint64_t,std::string>> ai_applied_operations_;
    ai::PreviewResult build_ai_preview(const std::vector<std::shared_ptr<const ai::ToolPlan>>&);
    ai::RuntimeSafety ai_safety() const;
    ai::Error ai_receipt(const ai::ToolCall&,const std::shared_ptr<const ai::Snapshot>&) const;
    struct AraToolEntry {Id id;AraToolPlugin plugin;};
    std::vector<AraToolEntry> ai_ara_catalog_;
    std::function<void(Id)> ai_ara_open_;
    std::function<void(Id)> ai_ara_close_;
    std::optional<ai::Selection> ai_selection_;
    ai::AraReadState ai_ara_read_state() const;
    ai::Error ai_ara_validate(const ai::ToolCall&) const;
    ai::PreviewResult ai_ara_preview(const std::vector<std::shared_ptr<const ai::ToolPlan>>&);
    void ai_ara_execute(const ai::ToolCall&);
    Connection ai_project_changed_, ai_graph_changed_;
    std::shared_ptr<pitch::Session> pitch_session_;
    Connection pitch_project_changed_;
    void require_ai_owner() const;
    ai::ContextKey ai_key() const;
    persistence::ProjectDocument document_;
    Services services_;
    std::shared_ptr<processing::GraphStore> graphs_;
    std::shared_ptr<audio::AudioEngine> engine_;
    std::unique_ptr<MidiInputs> midi_inputs_;
    std::shared_ptr<audio::ExternalMidiQueue> external_midi_;
    std::unique_ptr<MidiOutputs> midi_outputs_;
    std::map<std::string,std::string> instrument_errors_;
    std::uint64_t midi_route_revision_{~std::uint64_t{}},midi_route_generation_{};
    std::weak_ptr<IProjectStore> live_arranger_store_;
    std::weak_ptr<IProjectStore> bass_input_store_;
    std::set<std::string> bass_input_enabled_;
    std::weak_ptr<IProjectStore> prelisten_store_;
    std::map<std::string,double> track_prelisten_;
    std::map<std::string,int> prelisten_divisions_;
    std::optional<LiveArrangerPreview> live_arranger_preview_;
    std::shared_ptr<const Project> live_arranger_harmony_source_;
    std::shared_ptr<const audio::LiveVoicingTimeline> live_arranger_harmony_;
    void publish_midi_routes();
    std::shared_ptr<audio::EngineTransport> transport_;
    audio::ClickSettings click_settings_{};
    std::unique_ptr<MusicalTimeline> musical_;
    std::unique_ptr<audio::IAudioDevice> device_;
    std::shared_ptr<processing::PreparedGraph> prepared_;
    struct InsertRuntime {std::shared_ptr<processing::PreparedGraph> graph;std::optional<processing::GraphState> pending;bool settings_failed{};};
    std::map<std::string,InsertRuntime> insert_runtime_;
    std::map<std::string,std::pair<std::uint64_t,AutomationKey>> parameter_touches_;
    std::vector<AutomationWriteEntry> automation_writes_;
    struct AutomationLearn {Id track;std::optional<Id> clip;std::optional<AutomationKey> target;std::optional<MidiAutomationKey> midi;std::chrono::steady_clock::time_point last{};bool touched{};};
    std::optional<AutomationLearn> automation_learn_;
    std::optional<std::pair<Id,AutomationKey>> control_learn_;
    struct ControlGesture {
        Id track; AutomationKey target;
        std::optional<float> mix;
        std::chrono::steady_clock::time_point last;
    };
    std::vector<ControlGesture> control_gestures_;
    void finish_controls(bool all);
    void poll_temporary_cc();
    bool automation_stop_pending_{};
    std::optional<Sample> automation_seek_from_;
    void update_automation_write(AutomationWriteEntry&,std::optional<float>);
    void apply_automation_write(audio::MixerUpdate&) const;
    void poll_automation_write();
    void finish_automation_write(bool seek=false);
    float automation_manual_value(const Id&,const AutomationKey&) const;
    bool capture_insert_automation(const Id&,const std::vector<NativeInsert>&,bool commit);
    bool automation_take_pending() const noexcept;
    // Control-thread transaction: an empty key denotes Master, a null graph an empty chain.
    std::optional<std::string> staged_insert_target_;
    std::shared_ptr<processing::PreparedGraph> staged_insert_graph_;
    std::filesystem::path cab_root_;
    std::shared_ptr<audio::CabCollection> cab_library_{std::make_shared<audio::CabCollection>()};
    std::shared_ptr<audio::ReverbLibrary> reverb_library_{std::make_shared<audio::ReverbLibrary>()};
    struct ToneRequest {std::uint64_t revision{};std::map<std::string,std::string> metadata;std::string asset,model;std::optional<NativeInsert> rig;};
    struct ReverbRuntime {std::shared_ptr<audio::ReverbLoader> loader;std::optional<Id> track;Id slot;std::uint64_t observed{};std::optional<ToneRequest> tone;};
    std::vector<ReverbRuntime> reverb_runtime_;
    void stop_reverb_loaders();
    void poll_reverbs();
    const Project* preparing_project_{}; // Control-thread candidate, never published to project observers.
    std::uint64_t insert_generation_{};
    std::set<std::string> retained_insert_keys_;
    std::uint64_t plugin_edit_revision_{};
    std::optional<std::pair<Id,std::uint64_t>> processing_recovery_attempt_;
    std::uint64_t processing_recovery_count_{};
    ProcessingFaultReport processing_fault_report_{};
    bool processing_fault_report_active_{};
    std::map<std::string,std::shared_ptr<processing::PreparedGraph>> staged_insert_graphs_;
    // #375: one prepared channel-graph handoff in flight; audio adopts it at a block boundary.
    struct PendingLiveInsertSwitch {
        std::map<std::string,std::shared_ptr<processing::PreparedGraph>> graphs;
        std::map<std::string,std::vector<NativeInsert>> instrument_inserts;
        std::shared_ptr<audio::AudioEngine::PreparedInsertSwitch> transition;
    };
    PendingLiveInsertSwitch pending_live_insert_switch_;
    bool acknowledge_live_insert_switch();
    bool live_insert_switch_failed_{};
    bool live_insert_switch_applied_{};
    void publish_inserts();
    void capture_insert_state(Project&,std::optional<Id> authoritative={},bool callbacks_stopped=false);
    Workspace workspace_{Workspace::arrange};
    std::shared_ptr<audio::Recorder> recording_;
    Sample recording_visible_start_{}; // control-owned take origin; source may contain hidden prefix
    std::optional<Id> armed_;
    std::vector<Id> armed_tracks_;
    struct Capture { Id track; std::shared_ptr<audio::Recorder> recorder; };
    std::vector<Capture> captures_;
    std::vector<std::filesystem::path> last_takes_;
    struct MidiCapture {Id track;std::shared_ptr<audio::MidiRecorder> recorder;};
    std::vector<MidiCapture> midi_captures_;
    struct MidiWriteArm {Id clip,track;MidiAutomationKey key;AutomationMode mode;};
    std::vector<MidiWriteArm> midi_write_arms_;
    bool controller_pass_requested_{};
    bool controller_pass_active()const noexcept;
    void start_midi_controller_recording();
    std::string recording_error_,recording_stop_report_;
    std::filesystem::path last_take_;
    audio::RecordStatus last_recording_status_{};
    bool monitoring_{true};
    std::vector<Id> mixer_tracks_;
#ifdef MRS_HAS_ARA
    std::unique_ptr<ara::Arrangement> ara_;
    std::optional<LoopRange> ara_cycle_;
    std::shared_ptr<std::atomic<bool>> ara_cancel_;
    std::function<void()> ara_wait_;
    void synchronize_ara(const Project* = nullptr);
    void change_ara_bindings(std::vector<AraBinding>,const std::string& strict_source = {});
#endif
    std::uint64_t applied_mix_revision_{};
    void publish_mix();
    void prepare_mixer(audio::RenderGraph&);
    void prepare_midi_clips(audio::RenderGraph&);
    void prepare_inserts(audio::RenderGraph&,const audio::DeviceConfig&,bool retain=false);
    bool history(bool redo);
    bool publish_tempo(const Project&,const ICommand*,std::optional<bool> history={});
    std::shared_ptr<const Project> tempo_origin_,tempo_result_;
    bool tempo_follow_{};
    void edit_metadata(const ICommand&,bool staged=false);
    void edit_track_folders(const ICommand&);
    bool edit_timing(Project,const ICommand*,std::optional<bool> history={},bool midi=false,bool allow_loop=false,
                     bool harmony_metadata=false);
    std::weak_ptr<IProjectStore> smart_voicing_store_;
    std::optional<audio::SmartVoicingRoute> smart_voicing_preview_;
    const audio::SmartVoicingRoute* smart_voicing_route() const;
    bool has_arranged_clip_playback(const Project&) const;
    void sync_arm();
    void require_not_recording() const;
    std::filesystem::path path_, asset_root_;
    struct RetainedSeparation {Id result;SeparationFile file;};
    void save_project_impl(const std::filesystem::path&,bool new_version);
    std::map<std::string,RetainedSeparation> separation_files_;
    std::vector<std::shared_ptr<void>> separation_media_;
    void retain_separation_files(const SeparationResult&);
    std::string audio_name_{"Offline clock (no sound)"};
    std::string waveform_error_;
    std::uint64_t saved_project_revision_{}, saved_graph_revision_{};
    bool unsaved_{true};
    struct PreparedWavImport;
    struct WavImportJob;
    // Declared before assets_: worker waveforms retire before their staged files.
    std::vector<std::shared_ptr<PreparedWavImport>> import_staging_;
    std::shared_ptr<WavImportJob> wav_import_job_;
    std::vector<std::shared_ptr<WavImportJob>> retired_imports_;
    WavImportStatus wav_import_status_;
    std::shared_ptr<PreparedWavImport> prepare_wav_import_sync(const std::vector<std::filesystem::path>&);
    void commit_wav_import(const std::shared_ptr<PreparedWavImport>&,std::optional<Id>,Sample,std::optional<VideoRegion> camera={});
    void validate_wav_import(std::size_t,std::optional<Id>,Sample) const;
    void poll_wav_import();
    std::unique_ptr<transcription::Controller> transcription_;
    void poll_transcription();
    void commit_midi_project(Project,std::string operation);
    std::vector<std::shared_ptr<PlaybackPreparation>> playback_preparations_;
    void configure_playback_regions(const std::vector<PlaybackStem>&,bool publish);
    Id playback_source_project_;
    std::vector<Clip> playback_sources_;
    void install_playback(Project,std::map<std::string,std::shared_ptr<const audio::AudioData>>,
                          std::shared_ptr<PreparedWavImport>,audio::ClickSettings,std::optional<PerformancePlan>,
                          std::uint64_t,bool staged=false,std::vector<Id> live_tracks={});
    void activate_playback_impl(const std::shared_ptr<PlaybackPreparation>&,const PlaybackLayout&,bool);
    void poll_staged_playback();
    std::optional<PerformancePlan> performance_plan_;
    std::uint64_t performance_token_{};

    void stop_wav_imports();
    struct CachedAsset {
        std::shared_ptr<std::atomic<bool>> cancel{std::make_shared<std::atomic<bool>>(false)};
        std::shared_ptr<const audio::AudioData> data;
        std::future<audio::Waveform> pending;
        std::optional<audio::Waveform> peaks;
    };
    std::map<std::string,CachedAsset> assets_;
    struct StagedPlayback {
        std::shared_ptr<audio::AudioEngine::PreparedTransition> transition;
        Project project; std::vector<Clip> sources;
        std::map<std::string,CachedAsset> assets;
        std::vector<std::shared_ptr<PreparedWavImport>> media;
        std::vector<Id> tracks;std::map<std::string,InsertRuntime> inserts;
        std::shared_ptr<processing::PreparedGraph> prepared;
        audio::ClickSettings click;std::optional<PerformancePlan> performance;std::uint64_t token{};
    };
    std::shared_ptr<StagedPlayback> staged_playback_;
    struct StretchJob;
    std::shared_ptr<StretchJob> stretch_job_;
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    struct PitchJob;
    std::shared_ptr<PitchJob> pitch_job_;
    std::vector<std::shared_ptr<PitchJob>> retired_pitch_;
#endif
    std::vector<std::shared_ptr<StretchJob>> retired_stretch_;
    std::map<std::string,std::shared_ptr<const audio::StretchCache>> stretch_cache_;
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    std::shared_ptr<PitchNetProcessor> pitch_processor_;
#endif
    std::map<std::string,std::uint64_t> stretch_cache_used_;
    std::uint64_t stretch_cache_clock_{};
    unsigned stretch_workers_{};
    StretchStatus stretch_status_;
    bool stretch_publication_failed_{};
    std::uint64_t stretch_checked_revision_{~std::uint64_t{}};
    void poll_stretch();
    void stop_stretch();
    bool stretch_ready(bool check_source=false,const Id* track=nullptr);
    void await_pitch_export();
    // Control-owner Save As: rebind immutable pitch regions to the relocated
    // original media; never synthesize or generate audio inside Save.
    bool relocate_pitch_sources(const std::map<std::string,std::filesystem::path>&);
    std::shared_ptr<const audio::AudioData> clip_audio(const Clip&,std::shared_ptr<const audio::AudioData>);
    // Runtime source aliases preserve ProjectStore Undo while archives use Media/... paths.
    std::map<std::string,std::filesystem::path> owned_media_;
    std::optional<audio::DeviceConfig> device_config_;
    std::uint64_t audio_device_generation_{};
    std::vector<int> default_inputs_;
    std::optional<audio::DeviceInfo> device_info_;
    void validate_hardware(const Project&, const audio::DeviceConfig&) const;
    std::vector<int> selected_inputs(const Project&) const;
    std::vector<int> selected_inputs(const Project&, const std::vector<int>&) const;
    std::shared_ptr<const audio::AudioData> asset(const std::string&);
    void cache_asset(std::string, std::shared_ptr<const audio::AudioData>);
    void validate_audio_edit_capacity(const Project&);
    void edit(const ICommand&,std::optional<Id> authoritative={},bool retain_inserts=false,bool force_graph_rebuild=false);
#if defined(MRS_HAS_PITCHNET) && MRS_HAS_PITCHNET
    void edit_pitch_layout(const std::shared_ptr<pitch::Session>&,
        const std::vector<Id>&,const Clip&,const std::shared_ptr<const pitch::Analysis>&,const ICommand&);
#endif
    void edit_clip_command(const ICommand&);
    static bool drum_playback_changed(const Project&,const Project&);
    bool edit_clip_state(const Project&,const ICommand*,std::optional<bool> history={});
    bool edit_midi_velocities(const Project&,const Project&,const ICommand*,std::optional<bool> history={});
    bool refresh_clip_audio(const Project&);
    std::vector<audio::Voice> prepare_clip_voices(const Project&);
    std::vector<audio::Voice> prepare_clip_voices(const Project&,std::span<const Id>,std::uint32_t outputs,bool strict);
    void poll_clip_updates();
    std::vector<std::shared_ptr<audio::AudioEngine::PreparedTransition>> clip_updates_;
    std::shared_ptr<processing::PreparedGraph> prepare_offline_insert_chain(
        const std::vector<NativeInsert>& effects,const Id& track,std::uint32_t rate,
        std::uint32_t block,bool instrument,OfflineRenderSpeed,bool freeze=false);
    std::shared_ptr<PreparedInstrumentFreeze> make_instrument_freeze_plan(const Id&,FreezeMode,OfflineRenderSpeed);
    std::shared_ptr<PreparedMasterExport> prepare_audio_export(Sample begin,Sample end,
        std::span<const Id> stem_tracks,OfflineRenderSpeed);
    void resume_audio_after_render(bool restart);
    std::shared_ptr<PreparedMasterExport> active_export_;
    std::shared_ptr<PreparedFreezeBatch> active_freeze_batch_;
    // Unsaved projects render into private temp folders; keep them available
    // for Undo and the next Save As, then reclaim when the document closes.
    std::vector<std::shared_ptr<PreparedInstrumentFreeze>> temporary_freezes_;
    std::vector<std::shared_ptr<PreparedClipRender>> temporary_clip_renders_;
    void commit_freeze_change(const Project&,const ICommand*,std::optional<bool> history={});
    void commit_freeze_batch(std::span<const FreezeInstrument>);
    bool export_restart_device_{};
    void require_not_playing() const;
    void rebuild_audio(bool retain_inserts=false);
    void replace(persistence::ProjectDocument);
    audio::RenderGraph render(const audio::DeviceConfig&,bool retain_inserts=false);
    void start_empty_clock(bool prepare_plugins=false);
};
// File-backed source identity is calculated off the realtime thread. The key
// intentionally excludes path/placement and includes content + recipe + WAV geometry.
PitchAnalysisKey make_pitch_analysis_key(const std::filesystem::path&,std::string recipe,std::stop_token = {});
bool pitch_analysis_source_matches(const std::filesystem::path&,const PitchAnalysisKey&,std::stop_token = {});
std::shared_ptr<const pitch::Analysis> find_current_pitch_analysis(
    const std::shared_ptr<pitch::Session>&,const PitchInstance&,const std::filesystem::path&,std::stop_token = {});
} // namespace mrs::desktop
