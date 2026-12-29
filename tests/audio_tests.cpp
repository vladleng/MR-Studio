#include <mrs/audio.hpp>
#include <mrs/track_automation.hpp>
#include <mrs/processing.hpp>
#include <mrs/no_denormals.hpp>
#include "latency_fixture.hpp"
#include "audio_state_test_access.hpp"
#include <mrs/device.hpp>
#include <mrs/read_ahead.hpp>
#include <mrs/recording.hpp>
#include <mrs/midi_recording.hpp>
#include <mrs/waveform.hpp>
#include <mrs/musical.hpp>
#include <mrs/smart_voicing.hpp>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>
#include <thread>

namespace allocation_check {
thread_local bool enabled = false;
std::atomic<std::uint64_t> count{},frees{};
}
#ifdef _MSC_VER
#define MRS_TEST_NOINLINE __declspec(noinline)
#else
#define MRS_TEST_NOINLINE __attribute__((noinline))
#endif
// Keep deliberate malloc/free-backed allocation probes out of GCC's inlined
// mismatched-new-delete analysis; production allocations are still counted.
MRS_TEST_NOINLINE void* operator new(std::size_t bytes) {
    if (allocation_check::enabled) allocation_check::count.fetch_add(1);
    if (auto p = std::malloc(bytes ? bytes : 1)) return p;
    throw std::bad_alloc();
}
MRS_TEST_NOINLINE void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
MRS_TEST_NOINLINE void operator delete(void* p) noexcept { if(p&&allocation_check::enabled)++allocation_check::frees;std::free(p); }
MRS_TEST_NOINLINE void operator delete[](void* p) noexcept { ::operator delete(p); }
MRS_TEST_NOINLINE void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
MRS_TEST_NOINLINE void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
#undef MRS_TEST_NOINLINE
namespace {
using namespace mrs;
using namespace mrs::audio;
int assertions = 0;
void check(bool value, const char* text, int line) {
    ++assertions;
    if (!value) throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + text);
}
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)), #__VA_ARGS__, __LINE__)
template<class F> void rejects(F action) {
    bool failed = false;
    try { action(); } catch (const std::exception&) { failed = true; }
    CHECK(failed);
}
std::shared_ptr<const AudioData> data() {
    return std::make_shared<const AudioData>(AudioData{48000, 2, {0.1F,0.2F, 0.3F,0.4F, 0.5F,0.6F, 0.7F,0.8F}});
}
RenderGraph basic() {
    RenderGraph graph;
    graph.voices={{data(), 0, 0, 4, {{0,0,1}, {1,1,1}}}};
    graph.monitor={{0,0,0.5F}, {0,1,0.5F}};
    return graph;
}
#include "audio_performance_checks.hpp"
void indexed_clip_render() {
    auto graph = basic();
    const auto stereo = graph.voices.front();
    const auto mono = std::make_shared<const AudioData>(AudioData{48000, 1, {1, -1, 0.125F, -0.5F}});
    const auto add = [&](Sample start, Sample offset, Sample length, float gain, bool muted = false) {
        graph.voices.push_back({mono, start, offset, length, {{0,0,gain}, {0,1,-gain}}});
        graph.voices.back().muted = muted;
    };
    graph.voices.clear();
    // Graph order deliberately differs from start order. Cancellation makes a
    // change in accumulation order visible even if the same voices are selected.
    add(127, 0, 3, 0.75F);
    add(128, 0, 1, 0x1p-27F);
    add(126, 0, 4, 6.F);
    add(128, 0, 1, 0.25F, true);
    add(130, 1, 1, 0.25F);
    graph.voices.push_back(stereo);
    auto& faded = graph.voices.back();
    faded.start = 125;
    faded.fade_in = 3;
    faded.fade_out = 2;
    faded.routes = {{0,0,0.2F}, {1,1,-0.3F}};
    // More than max_voices can intersect one block without sounding together.
    for (Sample start = 220; start < 620; ++start) add(start, start % 4, 1, 0.125F);
    add(max_sample - 1, 3, 1, 0.125F);

    std::array<float, 1024> input{};
    std::array<float, 2048> output{};
    input[127] = 0.5F;
    input[129] = -0.375F;
    for (const auto block : {64U, 128U, 256U, 512U, 1024U}) {
        AudioEngine engine;
        engine.prepare({48000,1,2,block,block}, graph);
        CHECK(engine.enqueue({ControlKind::play}));
        const auto verify = [&](std::uint32_t frames, Sample position, std::optional<LoopRange> loop = {}) {
            const auto allocations = allocation_check::count.load();
            const auto frees = allocation_check::frees.load();
            allocation_check::enabled = true;
            engine.process(input.data(), output.data(), frames);
            allocation_check::enabled = false;
            CHECK(allocation_check::count.load() == allocations);
            CHECK(allocation_check::frees.load() == frees);
            // Reference: monitor first, then scan graph order for each sample.
            for (std::uint32_t frame = 0; frame < frames; ++frame) {
                if (loop && position >= loop->end) position = loop->start;
                std::array<float, 2> expected{input[frame] * 0.5F, input[frame] * 0.5F};
                for (const auto& voice : graph.voices) {
                    const auto relative = position - voice.start;
                    if (voice.muted || relative < 0 || relative >= voice.length) continue;
                    const auto source = static_cast<std::size_t>(relative + voice.source_offset) * voice.asset->channels;
                    const auto envelope = voice.envelope(relative);
                    for (const auto& route : voice.routes)
                        expected[route.output_channel] += voice.asset->samples[source + route.source_channel] * route.gain * envelope;
                }
                for (std::size_t c = 0; c < expected.size(); ++c)
                    CHECK(std::bit_cast<std::uint32_t>(output[2 * frame + c]) ==
                          std::bit_cast<std::uint32_t>(std::clamp(expected[c], -1.F, 1.F)));
                position = std::min(position + 1, max_sample);
            }
            if (loop && position == loop->end) position = loop->start;
            CHECK(engine.state().sample == position);
        };
        verify(block, 0);
        CHECK(engine.enqueue({ControlKind::seek,127}));
        verify(block - 1, 127);
        const LoopRange loop{125, 131};
        CHECK(engine.enqueue({ControlKind::loop,loop.start,loop.end}));
        CHECK(engine.enqueue({ControlKind::seek,130}));
        verify(block, 130, loop);
        CHECK(engine.enqueue({ControlKind::loop}));
        CHECK(engine.enqueue({ControlKind::seek,max_sample-1}));
        verify(block, max_sample - 1);
        CHECK(engine.state().playback == PlaybackState::stopped);
    }
}
void render() {
    indexed_clip_render();
    AudioEngine engine;
    {
        auto dense = basic();
        dense.voices.resize(max_voices, dense.voices.front());
        engine.prepare({48000,1,2,8}, dense);
        dense.voices.push_back(dense.voices.front());
        rejects([&]{engine.prepare({48000,1,2,8}, dense);});
        CHECK(engine.stopped_graph().voices.size() == max_voices);
        dense.voices.back().start = 4;
        engine.prepare({48000,1,2,8}, dense);
        CHECK(engine.stopped_graph().voices.size() == max_voices + 1);
    }
    engine.prepare({48000, 1, 2, 8}, basic());
    std::array<float, 8> out{};
    std::array<float, 4> in{0.1F,0.1F,0.1F,0.1F};
    engine.process(in.data(), out.data(), 4);
    CHECK(std::abs(out[0] - 0.05F) < 1e-6F); // monitoring while stopped
    CHECK(engine.state().sample == 0);
    CHECK(engine.enqueue({ControlKind::play}));
    const auto before_allocations = allocation_check::count.load();
    allocation_check::enabled = true;
    engine.process(in.data(), out.data(), 4);
    engine.observe(1000, 4, 0);
    allocation_check::enabled = false;
    CHECK(allocation_check::count.load() == before_allocations);
    CHECK(std::abs(out[0] - 0.15F) < 1e-6F && std::abs(out[7] - 0.85F) < 1e-6F);
    CHECK(engine.state().sample == 4);
    engine.process(in.data(), out.data(), 4); // past end -> silence + monitoring
    CHECK(std::abs(out[0] - 0.05F) < 1e-6F);
    auto graph = basic();
    graph.voices[0].start = 2; graph.voices[0].source_offset = 1; graph.voices[0].length = 2;
    graph.monitor.clear();
    engine.prepare({48000,0,2,8}, graph);
    CHECK(engine.enqueue({ControlKind::play}));
    engine.process(nullptr, out.data(), 4);
    CHECK(out[0] == 0 && out[3] == 0 && out[4] == 0.3F && out[7] == 0.6F);
    graph.voices[0].routes = {{0,0,16}, {1,1,16}};
    engine.prepare({48000,0,2,8}, graph);
    CHECK(engine.enqueue({ControlKind::play}));
    engine.process(nullptr, out.data(), 4);
    CHECK(out[4] == 1 && engine.metrics().clipped_samples > 0);
    graph.voices[0].routes[0].output_channel = 2;
    rejects([&] { engine.prepare({48000,0,2,8}, graph); });
    graph = basic();
    rejects([&] { engine.prepare({44100,1,2,8}, graph); });
    graph.voices[0].length = 5;
    rejects([&] { engine.prepare({48000,1,2,8}, graph); });
    graph = basic(); graph.monitor[0].input_channel = 1;
    rejects([&] { engine.prepare({48000,1,2,8}, graph); });
    graph = basic(); graph.voices[0].asset.reset();
    rejects([&] { engine.prepare({48000,1,2,8}, graph); });
    engine.prepare({48000,1,2,8}, basic());
    engine.process(nullptr, out.data(), 4);
    CHECK(engine.metrics().missing_inputs == 1);
    std::array<float, 18> oversized;
    oversized.fill(1);
    engine.process(nullptr, oversized.data(), 9);
    CHECK(engine.metrics().invalid_blocks == 1 && oversized.back() == 0);
    engine.process(nullptr, nullptr, 1);
    CHECK(engine.metrics().invalid_blocks == 2);
    AudioData nonfinite{48000,1,{std::numeric_limits<float>::quiet_NaN()}};
    rejects([&] { nonfinite.validate(); });
}
void transport() {
    auto engine = std::make_shared<AudioEngine>();
    engine->prepare({48000,1,2,8}, basic());
    auto service = std::make_shared<EngineTransport>(engine, Timeline{TimeMap{}, 48000});
    std::shared_ptr<ITransport> arrange = service, live = service;
    std::vector<TransportState> events;
    auto connection = live->subscribe([&](const auto& s) { events.push_back(s); });
    std::array<float, 8> output{};
    live->set_loop(LoopRange{0,4}); arrange->play();
    CHECK(live->state().playback == PlaybackState::stopped); // applied at callback boundary
    engine->process(nullptr, output.data(), 4); service->poll();
    CHECK(live->state().sample == 0 && events.size() == 1);
    CHECK(output[0] == 0.1F && output[7] == 0.8F);
    live->seek(3); engine->process(nullptr, output.data(), 4); service->poll();
    CHECK(arrange->state().sample == 3);
    CHECK(output[0] == 0.7F && output[2] == 0.1F);
    live->pause(); engine->process(nullptr, output.data(), 4); service->poll();
    CHECK(arrange->state().playback == PlaybackState::paused && arrange->state().sample == 3);
    CHECK(output[0] == 0);
    live->stop(); engine->process(nullptr, output.data(), 4); service->poll();
    CHECK(arrange->state().sample == 0 && arrange->state().loop.has_value());
    live->set_loop(std::nullopt); engine->process(nullptr, output.data(), 4); service->poll();
    CHECK(!arrange->state().loop);
    rejects([&] { live->seek(-1); });
    rejects([&] { live->set_loop(LoopRange{4,4}); });
    for (int i = 0; i < 63; ++i) live->play();
    rejects([&] { live->play(); }); // bounded backpressure
    engine->process(nullptr, output.data(), 4); service->poll();
    live->pause(); engine->process(nullptr, output.data(), 4);
    CHECK(live->state().playback == PlaybackState::paused);
}
void queue() {
    SpscQueue<std::uint64_t, 8> queue;
    for (std::uint64_t n = 0; n < 7; ++n) CHECK(queue.push(n));
    CHECK(!queue.push(8));
    std::uint64_t value = 0;
    for (std::uint64_t n = 0; n < 7; ++n) CHECK(queue.pop(value) && value == n);
    CHECK(!queue.pop(value));
    constexpr std::uint64_t total = 100000;
    std::atomic<bool> correct{true};
    std::thread consumer([&] {
        for (std::uint64_t n = 0; n < total; ++n) {
            std::uint64_t received = 0;
            while (!queue.pop(received)) std::this_thread::yield();
            if (received != n) correct = false;
        }
    });
    for (std::uint64_t n = 0; n < total; ++n)
        while (!queue.push(n)) std::this_thread::yield();
    consumer.join();
    CHECK(correct.load());
}
void put16(std::string& bytes, std::uint16_t word) {
    bytes.push_back(static_cast<char>(word & 255U)); bytes.push_back(static_cast<char>(word >> 8));
}
void put32(std::string& bytes, std::uint32_t word) {
    for (int shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<char>((word >> shift) & 255U));
}
std::string wav_bytes(std::uint16_t format, std::uint16_t bits, const std::string& payload) {
    std::string bytes = "RIFF"; put32(bytes, static_cast<std::uint32_t>(36 + payload.size()));
    bytes += "WAVEfmt "; put32(bytes,16); put16(bytes,format); put16(bytes,1); put32(bytes,48000);
    put32(bytes,48000 * (bits / 8)); put16(bytes,static_cast<std::uint16_t>(bits / 8)); put16(bytes,bits);
    bytes += "data"; put32(bytes,static_cast<std::uint32_t>(payload.size())); bytes += payload;
    return bytes;
}
struct TempFile {
    std::filesystem::path path;
    TempFile() {
        path = std::filesystem::temp_directory_path() / std::filesystem::path{u8"mrs-аудио-"};
        path += new_id().value + ".wav";
    }
    void write(const std::string& bytes) { std::ofstream out(path,std::ios::binary); out.write(bytes.data(),static_cast<std::streamsize>(bytes.size())); }
    ~TempFile() { std::error_code error; std::filesystem::remove(path,error); }
};
void wav() {
    TempFile file;
    std::string payload;
    put16(payload,0); put16(payload,32767); put16(payload,32768); put16(payload,16384);
    const auto original = wav_bytes(1,16,payload);
    file.write(original);
    const auto asset = load_wav(file.path);
    CHECK(asset.channels == 1 && asset.frames() == 4 && asset.sample_rate == 48000);
    CHECK(asset.samples[0] == 0 && asset.samples[2] == -1 && asset.samples[3] == 0.5F);
    rejects([&] { (void)load_wav(file.path,4); });
    payload.clear(); put32(payload, std::bit_cast<std::uint32_t>(0.25F)); put32(payload, std::bit_cast<std::uint32_t>(-0.5F));
    file.write(wav_bytes(3,32,payload));
    CHECK(load_wav(file.path).samples[1] == -0.5F);
    payload.clear(); put32(payload,0x80000000); put32(payload,0x40000000);
    file.write(wav_bytes(1,32,payload));
    CHECK(load_wav(file.path).samples[0] == -1 && load_wav(file.path).samples[1] == 0.5F);
    payload = std::string("\0\0\x80\0\0\x40",6);
    file.write(wav_bytes(1,24,payload));
    CHECK(load_wav(file.path).samples[0] == -1 && load_wav(file.path).samples[1] == 0.5F);
    file.write(original.substr(0,original.size()-1));
    rejects([&] { (void)load_wav(file.path); });
    auto bad = original; bad[0] = 'X'; file.write(bad);
    rejects([&] { (void)load_wav(file.path); });
    bad = original; bad[20] = 7; file.write(bad); // unknown format
    rejects([&] { (void)load_wav(file.path); });
    bad = original; bad[32] = 0; file.write(bad); // invalid block alignment
    rejects([&] { (void)load_wav(file.path); });
    payload.clear(); put32(payload,std::bit_cast<std::uint32_t>(std::numeric_limits<float>::infinity()));
    file.write(wav_bytes(3,32,payload));
    rejects([&] { (void)load_wav(file.path); });
    rejects([&] { (void)load_wav(file.path.string()+".missing"); });
}
void streaming() {
    {TempFile fadeFile;std::string ones;for(int i=0;i<16;++i)put32(ones,std::bit_cast<std::uint32_t>(1.f));fadeFile.write(wav_bytes(3,32,ones));
        const std::array<float,16> expected{0,1.f/3,2.f/3,1,1,1,1,1,1,1,1,1,1,2.f/3,1.f/3,0};
        for(bool streamed:{false,true})for(const auto duration:{0,1,4,16}){auto source=std::make_shared<const AudioData>(open_wav(fadeFile.path,streamed?0:1024));RenderGraph graph;graph.voices.push_back({source,0,0,16,{{0,0,1}}});graph.voices.front().fade_in=duration;graph.voices.front().fade_out=duration;
            AudioEngine faded;faded.prepare({48000,0,1,8},graph);CHECK(faded.enqueue({ControlKind::play}));std::array<float,8> output{};std::size_t position{};const auto allocations=allocation_check::count.load();
            for(const auto frames:{3u,5u,8u}){allocation_check::enabled=true;faded.process(nullptr,output.data(),frames);allocation_check::enabled=false;for(std::size_t i=0;i<frames;++i){const auto at=position+i;const auto wanted=duration==0?1.f:duration==1?(at==0||at==15?0.f:1.f):duration==16?static_cast<float>(at*(15-at))/225.f:expected[at];CHECK(std::abs(output[i]-wanted)<1e-6f);}position+=frames;}CHECK(allocation_check::count.load()==allocations&&faded.metrics().disk_underruns==0);
            const auto unmodified=open_wav(fadeFile.path);CHECK(std::all_of(unmodified.samples.begin(),unmodified.samples.end(),[](float v){return v==1.f;}));
            graph.voices.front().fade_in=17;rejects([&]{faded.prepare({48000,0,1,8},graph);});}
        for(const bool streamed:{false,true}){
            auto source=std::make_shared<const AudioData>(open_wav(fadeFile.path,streamed?0:1024));
            RenderGraph graph;
            auto& voice=graph.voices.emplace_back(Voice{source,0,0,16,{{0,0,1}}});
            voice.fade_in=voice.fade_out=12;
            voice.fade_curves={100,-65};
            AudioEngine curved;
            curved.prepare({48000,0,1,16},graph);
            CHECK(curved.enqueue({ControlKind::play}));
            std::array<float,16> output{};
            const auto before_allocations=allocation_check::count.load();
            const auto before_frees=allocation_check::frees.load();
            allocation_check::enabled=true;
            curved.process(nullptr,output.data(),16);
            allocation_check::enabled=false;
            CHECK(allocation_check::count.load()==before_allocations&&allocation_check::frees.load()==before_frees);
            for(std::size_t frame=0;frame<output.size();++frame){
                const auto t=std::min(1.,static_cast<double>(frame)/11.);
                const auto u=std::min(1.,static_cast<double>(15-frame)/11.);
                const auto expected_gain=std::sin(t*1.5707963267948966)*(.35*u+.65*(1.-std::cos(u*1.5707963267948966)));
                CHECK(std::abs(output[frame]-expected_gain)<1e-6);
            }
            voice.fade_curves.in=101;
            rejects([&]{curved.prepare({48000,0,1,16},graph);});
        }
    }

    TempFile file; std::string payload;
    constexpr Sample total = 160123;
    for (Sample f = 0; f < total; ++f) put32(payload,std::bit_cast<std::uint32_t>(static_cast<float>(f%127)/256.0F));
    file.write(wav_bytes(3,32,payload));
    auto asset = std::make_shared<const AudioData>(open_wav(file.path,0));
    CHECK(asset->file && asset->samples.empty() && asset->frames() == total);
    CHECK(open_wav(file.path).samples.size() == static_cast<std::size_t>(total));
    std::array<float,7> decoded{}; asset->file->read(8190,decoded);
    for (std::size_t n = 0; n < decoded.size(); ++n) CHECK(decoded[n] == static_cast<float>((8190+static_cast<Sample>(n))%127)/256.0F);
    rejects([&] { asset->file->read(total-1,decoded); });
    const Waveform peaks{*asset};
    const auto peak = peaks.range(0,total,0);
    CHECK(peak.minimum == 0 && peak.maximum == 126.0F/256.0F);
    auto cancel = std::make_shared<std::atomic<bool>>(true);
    rejects([&] { (void)Waveform(*asset,cancel); });
    // Repro for Song audio: 19 existing voices plus 58 prepared stretch
    // voices. All 77 file-backed clips must be published and audible.
    {
        RenderGraph large;large.mixer={{}};
        for(Sample i=0;i<77;++i){
            Voice voice{asset,i*128,i*128+1,128,{{0,0,1}}};voice.mixer_track=0;
            large.voices.push_back(std::move(voice));
        }
        AudioEngine many;
        auto initial=large;initial.voices.resize(19);
        many.prepare({48000,0,1,128},std::move(initial));
        auto plan=many.prepare_voice_transition(large.voices);
        many.quiesce();many.swap_voice_transition_stopped(plan);CHECK(many.acknowledge_transition(plan));plan.reset();
        auto hearEveryClip=[&]{
            CHECK(many.stopped_graph().voices.size()==77);
            CHECK(many.enqueue({ControlKind::play}));
            std::array<float,128> block{};
            const auto allocations=allocation_check::count.load(),frees=allocation_check::frees.load();
            for(int i=0;i<77;++i){
                allocation_check::enabled=true;many.process(nullptr,block.data(),128);allocation_check::enabled=false;
                CHECK(std::any_of(block.begin(),block.end(),[](float sample){return sample>.01f;}));
            }
            CHECK(many.metrics().disk_underruns==0&&many.metrics().disk_errors==0);
            CHECK(allocation_check::count.load()==allocations&&allocation_check::frees.load()==frees);
        };
        hearEveryClip();
        many.quiesce();many.prepare({48000,0,1,128},large);hearEveryClip();
    }
    auto engine = std::make_shared<AudioEngine>();
    {RenderGraph performanceGraph;performanceGraph.voices={{asset,0,0,total,{{0,0,1}}}};
        PerformancePlan policy;policy.end=total;policy.sections={{5,120000,PerformanceMode::skip}};
        performanceGraph.performance=policy;performanceGraph.performance_token=700;
        engine->prepare({48000,0,1,128},performanceGraph);CHECK(engine->enqueue({ControlKind::play}));std::array<float,128> pcm{};
        allocation_check::enabled=true;engine->process(nullptr,pcm.data(),128);allocation_check::enabled=false;
        for(Sample i=0;i<128;++i){const auto source=i<5?i:120000+i-5;CHECK(pcm[static_cast<std::size_t>(i)]==static_cast<float>(source%127)/256.f);}
        CHECK(engine->metrics().disk_underruns==0);
    }
    RenderGraph graph; graph.voices.push_back({asset,11,8188,100000,{{0,0,1}}});
    engine->prepare({48000,0,1,128},graph);
    EngineTransport transport{engine,Timeline{TimeMap{},48000}};
    std::array<float,128> output{}; transport.play();
    for (int b = 0; b < 300; ++b) {
        const auto before = allocation_check::count.load(); allocation_check::enabled = true;
        engine->process(nullptr,output.data(),128); allocation_check::enabled = false;
        CHECK(allocation_check::count.load() == before);
        for (Sample f = 0; f < 128; ++f) {
            const auto time = static_cast<Sample>(b)*128+f;
            CHECK(output[static_cast<std::size_t>(f)] == (time < 11 ? 0.0F : static_cast<float>((time-11+8188)%127)/256.0F));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(engine->metrics().disk_underruns == 0 && engine->metrics().disk_errors == 0);
    transport.pause(); engine->process(nullptr,output.data(),128);
    transport.seek(90000); engine->process(nullptr,output.data(),128);
    CHECK(engine->state().playback == PlaybackState::paused && engine->state().sample == 90000 && output[0] == 0);
    transport.set_loop(LoopRange{20,90008}); transport.play();
    engine->process(nullptr,output.data(),128);
    for (Sample f = 0; f < 128; ++f) {
        const auto time = f < 8 ? 90000+f : 20+f-8;
        CHECK(output[static_cast<std::size_t>(f)] == static_cast<float>((time-11+8188)%127)/256.0F);
    }
    CHECK(engine->metrics().disk_underruns == 0);
    transport.seek(60000); engine->process(nullptr,output.data(),128);
    for (Sample f = 0; f < 128; ++f) CHECK(output[static_cast<std::size_t>(f)] == static_cast<float>((60000+f-11+8188)%127)/256.0F);
    CHECK(engine->metrics().disk_underruns == 0);
    graph.voices = {{asset,0,8190,6,{{0,0,1}}},{asset,6,8196,10,{{0,0,1}}}};
    engine->prepare({48000,0,1,128},graph); transport.play(); engine->process(nullptr,output.data(),128);
    for (Sample f = 0; f < 16; ++f) CHECK(output[static_cast<std::size_t>(f)] == static_cast<float>((8190+f)%127)/256.0F);
    CHECK(output[16] == 0);
    graph.voices = {{asset,100,total-3,3,{{0,0,1}}}};
    engine->prepare({48000,0,1,128},graph); transport.play(); engine->process(nullptr,output.data(),128);
    CHECK(output[99] == 0 && output[103] == 0);
    for (Sample f = 0; f < 3; ++f) CHECK(output[static_cast<std::size_t>(100+f)] == static_cast<float>((total-3+f)%127)/256.0F);
    graph.voices = {{asset,0,0,total,{{0,0,1}}}};
    engine->prepare({48000,0,1,128},graph);
    transport.play();
    std::atomic<bool> running{true}, correct{true};
    Sample mismatch_frame{}; float mismatch_actual{}, mismatch_expected{};
    std::thread callback([&] {
        std::array<float,128> block{};
        while (running.load()) {
            allocation_check::enabled = true;
            engine->process(nullptr,block.data(),128);
            allocation_check::enabled = false;
            const auto first = engine->state().sample-128;
            for (Sample f = 0; f < 128; ++f)
                if (const auto expected = first+f < total ? static_cast<float>((first+f)%127)/256.0F : 0.0F; block[static_cast<std::size_t>(f)] != expected && correct.exchange(false)) {
                    mismatch_frame = first+f; mismatch_actual = block[static_cast<std::size_t>(f)]; mismatch_expected = expected;
                }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    try {
        for (int cycle=0; cycle<3; ++cycle) for (const auto target : {120000,50000,130000,1000,140000,70000}) {
            transport.seek(target);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    } catch (...) { running = false; callback.join(); throw; }
    running = false; callback.join();
    if (!correct.load()) std::cerr << "stream mismatch: frame=" << mismatch_frame << " actual=" << mismatch_actual << " expected=" << mismatch_expected << " underruns=" << engine->metrics().disk_underruns << '\n';
    CHECK(correct.load()); CHECK(engine->metrics().disk_underruns == 0); CHECK(allocation_check::count.load() == 0);
    // With the callback quiescent, queued UI seeks coalesce to the last ready
    // target. Do not allow a retry implementation to silently ignore seeks.
    for (const auto target : {120000,50000,130000,1000,140000,70000}) transport.seek(target);
    engine->process(nullptr,output.data(),128);
    CHECK(engine->state().sample == 70128);
    for (Sample f=0; f<128; ++f) CHECK(output[static_cast<std::size_t>(f)] == static_cast<float>((70000+f)%127)/256.0F);
    CHECK(engine->metrics().disk_underruns == 0);
    transport.seek(1000); transport.stop(); engine->process(nullptr,output.data(),128);
    CHECK(engine->state().sample == 0 && engine->state().playback == PlaybackState::stopped);
    std::filesystem::remove(file.path);
    rejects([&] { transport.seek(40000); });
    CHECK(engine->enqueue({ControlKind::seek,40000})); CHECK(engine->enqueue({ControlKind::play}));
    engine->process(nullptr,output.data(),128);
    CHECK(std::all_of(output.begin(),output.end(),[](float v) { return v == 0; }));
    CHECK(engine->metrics().disk_underruns == 1 && engine->state().sample == 40128);
    rejects([&] { engine->prepare({48000,0,1,128},graph); });
}


void loop_midi_recording() {
    using namespace mrs::processing;
    struct DrumHits final : IProcessor {
        std::vector<ParameterInfo> parameters() const override {return {};}
        void prepare(ProcessConfig) override {}
        void restore(const PluginState&) override {}
        PluginState capture() const override {return {};}
        bool set_parameter(std::uint32_t,float) noexcept override {return false;}
        std::optional<float> parameter_value(std::uint32_t) const noexcept override {return {};}
        std::uint32_t latency() const noexcept override {return 0;}
        bool live_safe() const noexcept override {return true;}
        void warm() override {}
        void reset() noexcept override {}
        void process(ProcessBlock block) noexcept override {
            for(const auto& hit:block.midi)
                if(hit.kind==MidiKind::note_on)block.audio[hit.offset]+=hit.data1==36?.25f:.125f;
        }
    };
    auto synth=demo_graph();
    synth.nodes.front().parameters.clear();
    const auto state=std::make_shared<const GraphState>(synth);
    const auto instrument=std::make_shared<PreparedGraph>(GraphSnapshot{state,0,false,false},
        ProcessConfig{48000,1,128,128,true},[](const auto&){return std::make_unique<DrumHits>();});
    const LoopRange loop{1000,1256};
    const auto take=std::make_shared<MidiRecorder>(loop.start,4096,8144,std::vector<std::uint16_t>{},loop);
    RenderGraph graph;
    graph.mixer.resize(1);
    graph.inserts={instrument};
    graph.live_midi={true};
    graph.midi_recordings={{0,take}};
    AudioEngine engine;
    engine.prepare({48000,0,1,128,128},std::move(graph),{PlaybackState::paused,loop.start,loop});
    CHECK(engine.enqueue({ControlKind::play}));
    std::array<float,128> output{};
    const auto pump=[&](float first) {
        const auto allocs=allocation_check::count.load(),frees=allocation_check::frees.load();
        allocation_check::enabled=true;
        engine.process(nullptr,output.data(),128);
        allocation_check::enabled=false;
        CHECK(allocation_check::count.load()==allocs&&allocation_check::frees.load()==frees);
        CHECK(output.front()==first);
    };
    const auto hit=[&](MidiKind kind,std::uint8_t pitch) {
        CHECK(engine.enqueue_live_midi({engine.midi_generation(),0,{0,kind,9,pitch,100}}));
    };
    hit(MidiKind::note_on,36);pump(.25f);
    hit(MidiKind::note_off,36);pump(0.f);
    hit(MidiKind::note_on,38);pump(.375f);
    hit(MidiKind::note_off,38);pump(0.f);
    pump(.375f);
    CHECK(take->finish(Timeline{TimeMap{},48000}).notes.size()==2);
}
void recording() {
    loop_midi_recording();
    TempFile file;
    auto recorder = std::make_shared<Recorder>(file.path,48000,100);
    const auto emptyPreview=recorder->preview();CHECK(emptyPreview&&emptyPreview->frames==0&&emptyPreview->peaks.empty());
    auto engine = std::make_shared<AudioEngine>();
    auto graph = basic(); graph.voices.front().start = 100; graph.recording = recorder;
    engine->prepare({48000,1,2,8},graph,{PlaybackState::paused,100,{}});
    EngineTransport transport{engine,Timeline{TimeMap{},48000}};
    std::array<float,4> input{0.25f,-0.5f,0.75f,0.125f};
    std::array<float,8> output{};
    engine->process(input.data(),output.data(),4);
    CHECK(recorder->status().frames == 0 && output[0] == 0.125f && engine->metrics().input_peak == 0.75f);
    transport.play();
    const auto before = allocation_check::count.load();
    allocation_check::enabled = true;
    engine->process(input.data(),output.data(),4);
    allocation_check::enabled = false;
    CHECK(allocation_check::count.load() == before);
    CHECK(std::abs(output[0]-0.225f) < 1e-6f && recorder->status().frames == 4);
    CHECK(engine->enqueue({ControlKind::monitor,0}));
    engine->process(input.data(),output.data(),4);
    CHECK(std::all_of(output.begin(),output.end(),[](float value) { return value == 0; }));
    CHECK(recorder->status().frames == 8);
    CHECK(engine->enqueue({ControlKind::pause}));
    engine->process(input.data(),output.data(),4);
    CHECK(recorder->status().frames == 8);
    graph.recording.reset();
    engine->prepare({48000,1,2,8},graph);
    auto result = recorder->finish();
    const auto peaks=recorder->preview();CHECK(peaks&&peaks->frames==8&&peaks->channels==1&&peaks->peaks.size()==1);
    CHECK(peaks->peaks.front().minimum==-.5f&&peaks->peaks.front().maximum==.75f);
    CHECK(result.frames == 8 && result.status.fault == RecordFault::none && !result.path.empty());
    const auto data = load_wav(file.path);
    CHECK(data.channels == 1 && data.sample_rate == 48000 && data.frames() == 8);
    for (std::size_t n=0; n<data.samples.size(); ++n) CHECK(data.samples[n] == input[n%4]); // raw, not monitor/backing mix
    rejects([&] { (void)recorder->finish(); });
    rejects([&] { Recorder existing(file.path,48000,0); });
    CHECK(load_wav(file.path).samples == data.samples);
    {
        TempFile loop_file;
        const LoopRange loop{100,106};
        auto take=std::make_shared<Recorder>(loop_file.path,48000,loop.start,std::vector<std::uint32_t>{0,1},loop);
        RenderGraph capture;capture.recording=take;
        RealtimeState initial;initial.sample=loop.start;initial.loop=loop;
        engine->prepare({48000,2,2,8},capture,initial);
        transport.play();
        std::array<float,8> stereo{.125f,-.125f,.25f,-.25f,.375f,-.375f,.5f,-.5f};
        const auto allocations=allocation_check::count.load(),frees=allocation_check::frees.load();
        allocation_check::enabled=true;
        engine->process(stereo.data(),output.data(),4);
        engine->process(stereo.data(),output.data(),4);
        allocation_check::enabled=false;
        CHECK(allocation_check::count.load()==allocations&&allocation_check::frees.load()==frees);
        CHECK(engine->state().sample==102&&take->status().frames==6);
        engine->prepare({48000,0,2,8},{});
        const auto finished=take->finish();
        CHECK(finished.frames==8&&finished.loop&&finished.loop->source==6&&finished.loop->length==2&&finished.loop->previous==0);
        const auto recorded=load_wav(loop_file.path);
        const std::vector<float> expected{.125f,-.125f,.25f,-.25f,.375f,-.375f,.5f,-.5f,.125f,-.125f,.25f,-.25f,.375f,-.375f,.5f,-.5f};
        CHECK(recorded.channels==2&&recorded.samples==expected);
    }
    for (const auto flag : {1U,2U}) {
        TempFile prefix; auto take = std::make_shared<Recorder>(prefix.path,48000,0);
        RenderGraph capture; capture.recording = take;
        engine->prepare({48000,1,2,8},capture); transport.play();
        engine->process(input.data(),output.data(),4);
        engine->process(input.data(),output.data(),4,flag);
        CHECK(take->status().frames == 4 && take->status().missing_blocks == 1 && take->status().fault == RecordFault::missing_input);
        engine->process(input.data(),output.data(),4);
        engine->prepare({48000,0,2,8},{});
        CHECK(take->finish().frames == 4 && load_wav(prefix.path).frames() == 4);
    }

    for (const auto change : {Control{ControlKind::seek,50},Control{ControlKind::loop,0,100}}) {
        TempFile jump; auto take = std::make_shared<Recorder>(jump.path,48000,0);
        RenderGraph capture; capture.recording = take;
        engine->prepare({48000,1,2,8},capture); transport.play();
        engine->process(input.data(),output.data(),4);
        CHECK(engine->enqueue(change)); engine->process(input.data(),output.data(),4);
        CHECK(take->status().fault == RecordFault::discontinuity && take->status().discontinuities == 1);
        CHECK(engine->state().sample == 8 && !engine->state().loop);
        engine->prepare({48000,0,2,8},{});
        CHECK(take->finish().frames == 4);
    }
    {
        TempFile missing; Recorder take(missing.path,48000,0);
        take.capture(input.data(),1,4,0); take.capture(nullptr,1,4,4); take.capture(input.data(),1,4,8);
        CHECK(take.status().fault == RecordFault::missing_input && take.status().frames == 4);
        CHECK(take.finish().frames == 4);
    }
    {
        TempFile jump; Recorder take(jump.path,48000,0);
        take.capture(input.data(),1,4,0); take.capture(input.data(),1,4,10);
        CHECK(take.status().fault == RecordFault::discontinuity && take.status().discontinuities == 1);
        CHECK(take.finish().frames == 4);
    }
    {
        TempFile over; Recorder take(over.path,48000,0);
        take.capture(input.data(),1,static_cast<std::uint32_t>(Recorder::capacity+1),0);
        CHECK(take.status().fault == RecordFault::overflow && take.status().dropped_blocks == 1);
        CHECK(take.finish().frames == 0 && !std::filesystem::exists(over.path));
    }
    {
        TempFile finite; Recorder take(finite.path,48000,0);
        std::array<float,4> samples{std::numeric_limits<float>::infinity(),0.25f,std::numeric_limits<float>::quiet_NaN(),-0.5f};
        take.capture(samples.data(),1,4,0);
        CHECK(take.finish().status.nonfinite_samples == 2);
        const auto finitePreview=take.preview();CHECK(finitePreview&&finitePreview->peaks.front().minimum==-.5f&&finitePreview->peaks.front().maximum==.25f);
        CHECK(load_wav(finite.path).samples == std::vector<float>({0,0.25f,0,-0.5f}));
    }
    {
        TempFile limit; Recorder take(limit.path,48000,max_sample-2);
        take.capture(input.data(),1,4,max_sample-2);
        CHECK(take.status().fault == RecordFault::size_limit && take.finish().frames == 0);
    }
    {
        // More than one ring revolution: drain concurrently, preserve order.
        TempFile wrap; Recorder take(wrap.path,48000,0);
        std::array<float,8192> block{};
        Sample position{};
        for (int n=0; n<80; ++n) {
            std::fill(block.begin(),block.end(),static_cast<float>(n)/64);
            take.capture(block.data(),1,static_cast<std::uint32_t>(block.size()),position);
            position += static_cast<Sample>(block.size());
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            if(const auto snapshot=take.preview()){CHECK(snapshot->frames<=position&&snapshot->peaks.size()<=2048);for(const auto p:snapshot->peaks)CHECK(std::isfinite(p.minimum)&&std::isfinite(p.maximum)&&p.minimum<=p.maximum);}
        }
        auto saved = take.finish(); CHECK(saved.status.fault == RecordFault::none && saved.frames == position);
        const auto reduced=take.preview();CHECK(reduced&&reduced->frames==position&&reduced->bin_frames==512&&reduced->peaks.size()==1280);
        CHECK(reduced->peaks.front().minimum==0&&reduced->peaks.back().maximum==79.f/64);
        const auto roundtrip = load_wav(wrap.path);
        for (int n=0; n<80; ++n) {
            CHECK(roundtrip.samples[static_cast<std::size_t>(n)*8192] == static_cast<float>(n)/64);
            CHECK(roundtrip.samples[static_cast<std::size_t>(n+1)*8192-1] == static_cast<float>(n)/64);
        }
    }
}

void device() {
    DeviceInfo d{5,"Vendor",{"Input 1","Input 2"},{"Out 1","Out 2"},32,1024,128,-1};
    CHECK(supports_buffer(d,32) && supports_buffer(d,64) && supports_buffer(d,128));
    CHECK(!supports_buffer(d,96) && !supports_buffer(d,0) && !supports_buffer(d,2048));
    DeviceConfig c; c.device = 5; c.inputs = {0};
    validate_device_config(d,c);
    c.inputs = {0,0}; rejects([&] { validate_device_config(d,c); });
    c.inputs = {2}; rejects([&] { validate_device_config(d,c); });
    c.inputs.clear(); c.outputs = {2}; rejects([&] { validate_device_config(d,c); });
    c.outputs.clear(); rejects([&] { validate_device_config(d,c); });
    c.outputs = {0,1}; c.buffer_frames = 96; rejects([&] { validate_device_config(d,c); });
    d.granularity = 32; CHECK(supports_buffer(d,96) && !supports_buffer(d,100));
    d.granularity = 0; CHECK(supports_buffer(d,128) && !supports_buffer(d,64));
    c.buffer_frames = 128; c.device = 6; rejects([&] { validate_device_config(d,c); });
}
void metrics() {
    AudioEngine engine;
    std::array<float,256> output{};
    for (int i=0; i<3; ++i) engine.process(nullptr,output.data(),128);
    engine.observe(100000,128,0);
    engine.observe(200000,128,2|4);
    engine.observe(3000000,128,0);
    const auto m = engine.metrics();
    CHECK(m.callbacks == 3 && m.measured_callbacks == 3 && m.max_callback_ns == 3000000);
    CHECK(m.input_overflows == 1 && m.output_underflows == 1 && m.deadline_misses == 1);
    CHECK(m.min_frames == 128 && m.max_frames == 128);
    CHECK(m.p50_load_percent == 8 && m.p99_load_percent == 100);
}
void independence() {
    auto engine = std::make_shared<AudioEngine>();
    engine->prepare({48000,1,2,128}, basic());
    EngineTransport control{engine, Timeline{TimeMap{},48000}};
    control.set_loop(LoopRange{0,4}); control.play();
    std::atomic<bool> run{true};
    std::thread audio([&] {
        std::array<float,256> output{};
        const auto before = allocation_check::count.load();
        allocation_check::enabled = true;
        while (run.load()) engine->process(nullptr,output.data(),128);
        allocation_check::enabled = false;
        if (allocation_check::count.load() != before) run = false;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto before = engine->metrics().callbacks;
    std::this_thread::sleep_for(std::chrono::milliseconds(100)); // frozen UI/control pump
    const auto after = engine->metrics().callbacks;
    run = false; audio.join();
    CHECK(after > before);
    CHECK(allocation_check::count.load() == 0);
    control.poll();
    CHECK(control.state().playback == PlaybackState::playing);
}
}
void hardware() {
    auto asset = std::make_shared<AudioData>(); asset->channels = 2;
    for (int i=0; i<8192; ++i) { asset->samples.push_back(0.25f); asset->samples.push_back(0.5f); }
    RenderGraph graph; graph.mixer = {{},{},{}}; graph.buses = {false,true,false};
    graph.outputs = {1,no_mixer_track,no_mixer_track}; graph.hardware_outputs = {{},{4,5},{}}; graph.master_outputs = {2,3}; graph.master_gain = 0.5f;
    graph.voices = {{asset,0,0,8192,{{0,0,1},{1,1,1}}},{asset,0,0,8192,{{0,0,1},{1,1,1}}}};
    graph.voices[0].mixer_track=0; graph.voices[1].mixer_track=2;
    AudioEngine engine; engine.prepare({48000,0,6,512},graph); CHECK(engine.enqueue({ControlKind::play})); std::array<float,3072> out{};
    allocation_check::count=0; allocation_check::enabled=true; engine.process(nullptr,out.data(),512); allocation_check::enabled=false;
    CHECK(allocation_check::count == 0);
    for (std::size_t i=0; i<512; ++i) { const auto offset=i*6; CHECK(out[offset] == 0 && out[offset+1] == 0 && out[offset+2] == 0.125f && out[offset+3] == 0.25f && out[offset+4] == 0.25f && out[offset+5] == 0.5f); }
    MixerUpdate mix; mix.count=3; mix.master_gain=0; CHECK(engine.enqueue_mix(mix)); engine.process(nullptr,out.data(),512);
    CHECK(out[3068] == 0 && out[3069] == 0 && out[3070] == 0.25f && out[3071] == 0.5f);
    graph.hardware_outputs[1]={3}; graph.master_outputs={3}; engine.prepare({48000,0,6,512},graph); CHECK(engine.enqueue({ControlKind::play})); engine.process(nullptr,out.data(),512);
    CHECK(out[3] == 0.5625f && out[0] == 0 && out[4] == 0); // mono average direct .375 + master .1875
    engine.process(nullptr,out.data(),512); CHECK(out[3] == 0.5625f); // direct buffer cleared every callback
    graph.master_gain=4; engine.prepare({48000,0,6,512},graph); CHECK(engine.enqueue({ControlKind::play})); engine.process(nullptr,out.data(),512); CHECK(out[3] == 1 && engine.metrics().clipped_samples > 0);
    auto bad=graph; bad.hardware_outputs[1]={6}; rejects([&] { engine.prepare({48000,0,6,512},bad); });
    bad=graph; bad.hardware_outputs[0]={0}; rejects([&] { engine.prepare({48000,0,6,512},bad); });
    bad=graph; bad.master_outputs={0,0}; rejects([&] { engine.prepare({48000,0,6,512},bad); });
    // Monitoring reaches an independently routed cue bus while transport is stopped.
    graph.voices.clear(); graph.master_gain=1; graph.monitor={{0,0,1},{0,1,1}}; graph.monitor_track=0;
    engine.prepare({48000,1,6,512},graph); std::array<float,512> input{}; input.fill(0.25f); engine.process(input.data(),out.data(),512); CHECK(out[3] == 0.25f && out[0] == 0);
}
void master_export() {
    auto asset=std::make_shared<AudioData>();asset->channels=2;
    for(int i=0;i<256;++i){asset->samples.push_back(.25f);asset->samples.push_back(.5f);}
    RenderGraph graph;graph.mixer={{},{}};graph.hardware_outputs={{},{4,5}};graph.master_outputs={2,3};graph.master_gain=6.f;
    graph.click.playback=false;graph.click.level=100;
    graph.voices={{asset,0,0,256,{{0,0,1},{1,1,1}}},{asset,0,0,256,{{0,0,1},{1,1,1}}}};
    graph.voices[0].mixer_track=0;graph.voices[1].mixer_track=1;
    AudioEngine engine;engine.prepare({48000,0,6,128},graph);CHECK(engine.enqueue({ControlKind::play}));
    std::array<float,768> scratch{};std::array<float,256> stereo{};
    allocation_check::count=0;allocation_check::frees=0;allocation_check::enabled=true;
    const auto ok=engine.render_master_block(scratch,stereo);
    allocation_check::enabled=false;
    CHECK(ok&&allocation_check::count==0&&allocation_check::frees==0);
    CHECK(engine.state().sample==128);
    for(std::size_t i=0;i<128;++i){
        CHECK(stereo[i*2]==1.5f&&stereo[i*2+1]==3.f);
        CHECK(scratch[i*6+2]==1.f&&scratch[i*6+3]==1.f);
        CHECK(scratch[i*6+4]==.25f&&scratch[i*6+5]==.5f);
    }
    CHECK(!engine.render_master_block(scratch,std::span<float>(stereo).first(255)));
    CHECK(engine.state().sample==128);
    std::array<float,18> last_scratch{};std::array<float,6> last{};
    CHECK(engine.render_master_block(last_scratch,last));
    CHECK(engine.state().sample==131&&last[0]==1.5f&&last[5]==3.f);
    // Test the metronome separately: an enabled click is intentionally mixed into
    // device scratch after capture and can reduce or increase a clipped sample.
    graph.master_gain=.5f;
    engine.prepare({48000,0,6,128},graph);CHECK(engine.enqueue({ControlKind::play}));
    std::array<float,768> no_click_scratch{};
    std::array<float,256> no_click_master{};
    CHECK(engine.render_master_block(no_click_scratch,no_click_master));
    graph.click.playback=true;
    engine.prepare({48000,0,6,128},graph);CHECK(engine.enqueue({ControlKind::play}));
    CHECK(engine.render_master_block(scratch,stereo));
    CHECK(stereo==no_click_master&&scratch!=no_click_scratch);
    for(std::size_t i=0;i<128;++i)CHECK(stereo[i*2]==.125f&&stereo[i*2+1]==.25f);
    // A real prepared master insert must be included before the fader.
    {
        using namespace mrs::processing;
        RenderGraph fx_graph;fx_graph.voices={graph.voices.front()};fx_graph.mixer={{}};
        fx_graph.master_gain=.5f;
        NativeInsert insert;insert.id=new_id();insert.kind=InsertKind::gain;insert.gain=.5f;
        const std::array<NativeInsert,1> fx{insert};
        auto saved=std::make_shared<const GraphState>(insert_graph(fx));
        fx_graph.master_inserts=std::make_shared<PreparedGraph>(GraphSnapshot{saved,0,false,false},ProcessConfig{48000,2,128});
        engine.prepare({48000,0,2,128},fx_graph);CHECK(engine.enqueue({ControlKind::play}));
        std::array<float,256> fx_scratch{};
        CHECK(engine.render_master_block(fx_scratch,stereo));
        for(std::size_t i=0;i<128;++i)CHECK(stereo[i*2]==.0625f&&stereo[i*2+1]==.125f);
    }
    engine.prepare({48000,0,6,128},graph,{PlaybackState::paused,0,LoopRange{0,128}});
    CHECK(engine.enqueue({ControlKind::play}));CHECK(!engine.render_master_block(scratch,stereo));
}
void offline_range() {
    using namespace mrs::processing;
    auto asset=std::make_shared<AudioData>();asset->channels=2;
    for(int i=0;i<32;++i){asset->samples.push_back(static_cast<float>(i+1)/64.f);asset->samples.push_back(static_cast<float>(i+1)/32.f);}
    RenderGraph graph;graph.voices={{asset,0,0,32,{{0,0,1},{1,1,1}}}};
    auto state=demo_graph();state.nodes.front().parameters.clear();
    graph.master_inserts=std::make_shared<PreparedGraph>(GraphSnapshot{std::make_shared<const GraphState>(state),0,false,false},
        ProcessConfig{48000,2,4},[](const auto&){return std::make_unique<LatencyFixture>(5);});
    std::vector<float> output;
    Sample previous=0;
    const auto result=render_master_range({48000,0,2,4},std::move(graph),3,12,{
        [&](std::span<const float> block){output.insert(output.end(),block.begin(),block.end());},
        [&](const OfflineRenderProgress& p){
            CHECK(p.processed>=previous&&p.processed<=p.total&&p.total==17&&p.requested==9);
            CHECK(p.written==static_cast<Sample>(output.size()/2));
            previous=p.processed;return true;
        }
    });
    CHECK(result.completed&&result.frames_written==9&&output.size()==18&&previous==17);
    for(std::size_t i=0;i<output.size();++i)CHECK(output[i]==asset->samples[6+i]);
    CHECK(result.peak==12.f/32.f);
    RenderGraph plain;plain.voices={{asset,0,0,32,{{0,0,1},{1,1,1}}}};
    output.clear();
    const auto cancelled=render_master_range({48000,0,2,4},plain,0,20,{
        [&](std::span<const float> block){output.insert(output.end(),block.begin(),block.end());},
        [](const OfflineRenderProgress& p){return p.written<4;}
    });
    CHECK(!cancelled.completed&&cancelled.frames_written==4&&output.size()==8);
    const auto immediate=render_master_range({48000,0,2,4},plain,0,20,{
        [](std::span<const float>){throw std::runtime_error("unexpected output");},
        [](const OfflineRenderProgress&){return false;}
    });
    CHECK(!immediate.completed&&immediate.frames_written==0);
    rejects([&]{render_master_range({48000,0,2,4},plain,5,5,{[](std::span<const float>){}});});
    rejects([&]{render_master_range({48000,0,2,4},plain,0,20,{[](std::span<const float>){throw std::runtime_error("sink failure");}});});
}
void offline_loaded_instrument() {
    using namespace mrs::processing;
    struct Sampler final : IProcessor {
        bool ready{};
        bool supports_fast{true};
        std::optional<OfflineRenderSpeed> prepared_speed;
        std::optional<OfflineRenderSpeed> speed;
        std::vector<ParameterInfo> parameters() const override { return {}; }
        void prepare(ProcessConfig) override { ready=false; }
        void restore(const PluginState&) override { ready=false; }
        PluginState capture() const override { return {}; }
        bool set_parameter(std::uint32_t,float) noexcept override { return false; }
        std::optional<float> parameter_value(std::uint32_t) const noexcept override { return {}; }
        std::uint32_t latency() const noexcept override { return 0; }
        bool live_safe() const noexcept override { return false; }
        void warm() override {}
        void reset() noexcept override {}
        bool can_borrow_instrument(bool) const noexcept override { return true; }
        void prepare_instrument_render(OfflineRenderSpeed selected) override {
            if(selected==OfflineRenderSpeed::fast&&!supports_fast)
                throw std::runtime_error("Offline setup refused");
            prepared_speed=selected;
        }
        void restore_instrument_render() noexcept override { prepared_speed.reset(); }
        void begin_instrument_render(OfflineRenderSpeed selected) noexcept override { speed=selected; }
        void end_instrument_render() noexcept override { speed.reset(); }
        void process(ProcessBlock block) noexcept override {
            if(!block.playing)ready=true;
            if(ready)for(const auto& hit:block.midi)if(hit.kind==MidiKind::note_on)
                block.audio[hit.offset*2]+=hit.data1==36?.25f:.125f;
        }
    };
    NativeInsert instrument;
    instrument.id={"sampler"};instrument.kind=InsertKind::vst3;
    instrument.plugin_path="sampler.vst3";instrument.class_id="00000000000000000000000000000001";
    const auto state=std::make_shared<const GraphState>(insert_graph(std::array{instrument}));
    const GraphSnapshot snapshot{state,0,false,false};
    unsigned creations{};
    Sampler* sampler{};
    const ProcessorFactory factory=[&](const NodeState&){
        auto created=std::make_unique<Sampler>();
        if(++creations==1)sampler=created.get();
        return created;
    };
    const auto live=std::make_shared<PreparedGraph>(snapshot,ProcessConfig{48000,2,64,64,true},factory);
    std::array<float,128> live_pcm{};
    live->process(live_pcm.data(),64);
    const auto borrow=[&](OfflineRenderSpeed speed=OfflineRenderSpeed::fast){
        return std::make_shared<PreparedGraph>(snapshot,ProcessConfig{48000,2,512,512,true,true},factory,false,live,speed);
    };
    RenderGraph graph;
    graph.mixer.resize(1);
    graph.midi_notes={{{0,25,36,127,9},{0,25,38,127,9}}};
    graph.inserts={std::make_shared<PreparedGraph>(snapshot,ProcessConfig{48000,2,512,512,true,true},factory)};
    const auto cold=render_master_range({48000,0,2,512},graph,0,128,{[](std::span<const float>){}});
    CHECK(cold.completed&&cold.peak==0.f);
    graph.inserts={borrow()};
    rejects([&]{(void)borrow();});
    std::vector<float> output;
    CHECK(render_master_range({48000,0,2,512},graph,0,128,{
        [&](std::span<const float> pcm){
            CHECK(sampler->speed==OfflineRenderSpeed::fast&&sampler->prepared_speed==sampler->speed);
            output.insert(output.end(),pcm.begin(),pcm.end());
        }
    }).completed);
    CHECK(creations==2&&!sampler->speed&&output.size()==256&&output.front()==.375f&&output[2]==0.f);
    rejects([&]{render_master_range({48000,0,2,512},graph,0,128,{[](std::span<const float>){}});});
    graph.inserts.clear();
    graph.inserts={borrow()};
    rejects([&]{render_master_range({48000,0,2,512},graph,0,128,{
        [](std::span<const float>){throw std::runtime_error("sink failed");}
    });});
    graph.inserts.clear();
    graph.inserts={borrow()};
    const auto cancelled=render_stem_range({48000,0,2,512},graph,0,128,std::array<std::size_t,1>{0},{
        [](std::size_t track,std::span<const float> pcm){CHECK(track==0&&pcm.front()==.375f);},
        [](const OfflineRenderProgress& progress){return progress.written==0;}
    });
    CHECK(!cancelled.completed&&cancelled.frames_written==64&&creations==2&&!sampler->speed);
    graph.inserts.clear();
    CHECK(!sampler->prepared_speed);
    sampler->supports_fast=false;
    rejects([&]{(void)borrow();});
    graph.inserts={borrow(OfflineRenderSpeed::realtime)};
    const auto started=std::chrono::steady_clock::now();
    const auto real_time=render_master_range({48000,0,2,512},graph,0,4800,{
        [&](std::span<const float> pcm){CHECK(!pcm.empty()&&sampler->speed==OfflineRenderSpeed::realtime);}
    },OfflineRenderSpeed::realtime);
    CHECK(real_time.completed&&real_time.peak==.375f&&creations==2&&!sampler->speed);
    CHECK(std::chrono::steady_clock::now()-started>=std::chrono::milliseconds(80));
    graph.inserts.clear();
    CHECK(!sampler->prepared_speed);
}
void offline_stems() {
    using namespace mrs::processing;
    auto asset=std::make_shared<AudioData>();asset->channels=2;
    for(int i=0;i<32;++i){asset->samples.push_back(.25f);asset->samples.push_back(.5f);}
    const auto latency=[](std::uint32_t frames){
        auto state=demo_graph();state.nodes.front().parameters.clear();
        return std::make_shared<PreparedGraph>(GraphSnapshot{std::make_shared<const GraphState>(state),0,false,false},
            ProcessConfig{48000,2,4},[frames](const auto&){return std::make_unique<LatencyFixture>(frames);});
    };
    const auto make_graph=[&]{
        RenderGraph graph;
        graph.mixer={{},{.5f,0,false,false},{}};
        graph.voices={{asset,0,0,32,{{0,0,1},{1,1,1}}},
                      {asset,5,0,20,{{0,0,1},{1,1,1}}},
                      {asset,0,0,32,{{0,0,1},{1,1,1}}}};
        for(std::size_t i=0;i<3;++i)graph.voices[i].mixer_track=i;
        graph.inserts={latency(5),{},{}};
        graph.master_inserts=latency(9);graph.master_gain=0.f;
        return graph;
    };
    const std::array<std::size_t,2> tracks{1,0};
    std::array<std::vector<float>,3> output;
    std::size_t calls{};
    const auto result=render_stem_range({48000,0,2,4},make_graph(),3,12,tracks,{
        [&](std::size_t track,std::span<const float> block){
            CHECK(track==tracks[calls++%tracks.size()]);
            output[track].insert(output[track].end(),block.begin(),block.end());
        },
        [&](const OfflineRenderProgress& p){CHECK(p.total==17&&p.requested==9);return true;}
    });
    CHECK(result.completed&&result.frames_written==9&&result.peak==.5f);
    CHECK(output[0].size()==18&&output[1].size()==18&&output[2].empty());
    for(std::size_t i=0;i<9;++i){
        CHECK(output[0][2*i]==.25f&&output[0][2*i+1]==.5f);
        CHECK(output[1][2*i]==(i<2?0.f:.125f)&&output[1][2*i+1]==(i<2?0.f:.25f));
    }
    const auto cancel=render_stem_range({48000,0,2,4},make_graph(),0,20,tracks,{
        [](std::size_t,std::span<const float>){},[](const OfflineRenderProgress& p){return p.written==0;}
    });
    CHECK(!cancel.completed&&cancel.frames_written>0);
    // A terminal subgroup is exported as its combined contribution, not as
    // separate upstream files. This includes its own fader and PDC.
    auto group=make_graph();
    group.voices.pop_back();
    group.buses={false,false,true};
    group.outputs={2,2,no_mixer_track};
    group.mixer[2].gain=.5f;
    const std::array<std::size_t,1> group_track{2};
    std::vector<float> combined;
    const auto grouped=render_stem_range({48000,0,2,4},std::move(group),3,12,group_track,{
        [&](std::size_t track,std::span<const float> data){
            CHECK(track==2);combined.insert(combined.end(),data.begin(),data.end());
        }
    });
    CHECK(grouped.completed&&combined.size()==18);
    for(std::size_t i=0;i<9;++i) {
        CHECK(combined[2*i]==(i<2?.125f:.1875f));
        CHECK(combined[2*i+1]==(i<2?.25f:.375f));
    }
    // A slow vendor processor is legal offline. It must stay on the render
    // owner even if the input configuration requests RT workers/watchdog.
    struct Slow final:IProcessor {
        std::thread::id owner;std::atomic<unsigned>& calls;std::atomic<bool>& wrong;
        Slow(std::thread::id id,std::atomic<unsigned>& c,std::atomic<bool>& w):owner(id),calls(c),wrong(w){}
        std::vector<ParameterInfo> parameters()const override{return {};}
        void prepare(ProcessConfig)override{}
        void restore(const PluginState&)override{}
        PluginState capture()const override{return {};}
        bool set_parameter(std::uint32_t,float)noexcept override{return false;}
        std::optional<float> parameter_value(std::uint32_t)const noexcept override{return {};}
        std::uint32_t latency()const noexcept override{return 0;}
        bool live_safe()const noexcept override{return true;}
        void warm()override{}
        void reset()noexcept override{}
        void process(ProcessBlock)noexcept override{
            if(std::this_thread::get_id()!=owner)wrong=true;
            ++calls;std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
    };
    std::atomic<unsigned> selected_calls{},excluded_calls{};std::atomic<bool> wrong{};
    const auto slow=[&](auto& calls){
        auto state=demo_graph();state.nodes.front().parameters.clear();
        return std::make_shared<PreparedGraph>(GraphSnapshot{std::make_shared<const GraphState>(state),0,false,false},
            ProcessConfig{48000,2,4},[&](const auto&){return std::make_unique<Slow>(std::this_thread::get_id(),calls,wrong);});
    };
    auto selective=make_graph();selective.inserts={slow(selected_calls),slow(selected_calls),slow(excluded_calls)};
    selected_calls=0;excluded_calls=0;wrong=false;
    RenderConfig offline{48000,0,2,4};offline.processing_workers=3;offline.worker_wait_ms=1;offline.adaptive_parallel=false;
    const auto slow_result=render_stem_range(offline,std::move(selective),0,8,tracks,{[](std::size_t,std::span<const float>){}});
    CHECK(slow_result.completed&&slow_result.frames_written==8&&selected_calls.load()>0&&excluded_calls.load()==0&&!wrong.load());
    // Main inputs and active sends recursively feed selected buses.
    RenderGraph routes;routes.mixer.resize(5);routes.outputs={2,no_mixer_track,3,no_mixer_track,no_mixer_track};
    routes.sends={ {},{{3,.5f,false}},{},{},{{3,0.f,false}} };
    const std::array<std::size_t,1> bus{3};
    CHECK(stem_render_dependencies(routes,bus)==std::vector<bool>({true,true,true,true,false}));
    bool unexpected_write=false;
    const auto sink=[&](std::size_t,std::span<const float>){unexpected_write=true;};
    const std::array<std::size_t,2> duplicate{0,0};
    rejects([&]{render_stem_range({48000,0,2,4},make_graph(),0,20,duplicate,{sink});});
    const std::array<std::size_t,1> invalid{3};
    rejects([&]{render_stem_range({48000,0,2,4},make_graph(),0,20,invalid,{sink});});
    auto routed=make_graph();routed.buses={false,false,true};routed.outputs={2,no_mixer_track,no_mixer_track};
    rejects([&]{render_stem_range({48000,0,2,4},routed,0,20,tracks,{sink});});
    auto direct=make_graph();direct.hardware_outputs={{0,1},{},{}};
    rejects([&]{render_stem_range({48000,0,2,4},direct,0,20,tracks,{sink});});
    CHECK(!unexpected_write);
}
void offline_streaming() {
    TempFile file;std::string payload;
    constexpr Sample total=30000;
    for(Sample i=0;i<total;++i)put32(payload,std::bit_cast<std::uint32_t>(static_cast<float>(i%127)/256.f));
    file.write(wav_bytes(3,32,payload));
    const auto disk=std::make_shared<const AudioData>(open_wav(file.path,0));
    const auto pcm=std::make_shared<const AudioData>(load_wav(file.path));
    CHECK(disk->file&&disk->samples.empty());
    const auto make_graph=[](const std::shared_ptr<const AudioData>& source){
        RenderGraph graph;graph.mixer={{},{}};graph.voices={
            {source,11,8188,17003,{{0,0,1},{0,1,.5f}}},
            {source,510,17000,511,{{0,0,.5f},{0,1,1}}}};
        graph.voices[0].mixer_track=0;graph.voices[0].fade_in=13;graph.voices[0].fade_out=21;
        graph.voices[1].mixer_track=1;graph.voices[1].fade_in=7;
        graph.master_gain=.5f;return graph;
    };
    RenderConfig config{48000,0,2,257};config.processing_block=113;
    std::vector<float> expected,actual;
    const auto reference=render_master_range(config,make_graph(pcm),7,18001,{
        [&](std::span<const float> block){expected.insert(expected.end(),block.begin(),block.end());}});
    const auto rendered=render_master_range(config,make_graph(disk),7,18001,{
        [&](std::span<const float> block){actual.insert(actual.end(),block.begin(),block.end());}});
    CHECK(reference.completed&&rendered.completed&&rendered.frames_written==17994);
    CHECK(expected==actual&&reference.peak==rendered.peak&&actual.size()==35988);
    CHECK(disk->samples.empty());
    actual.clear();
    const auto cancelled=render_master_range(config,make_graph(disk),0,18001,{
        [&](std::span<const float> block){actual.insert(actual.end(),block.begin(),block.end());},
        [](const OfflineRenderProgress& p){return p.written<257;}});
    CHECK(!cancelled.completed&&cancelled.frames_written==257&&actual.size()==514);
    // Retained immutable metadata, but file is truncated after inspection.
    std::filesystem::resize_file(file.path,44+100*4);
    const auto immediate=render_master_range(config,make_graph(disk),0,18001,{
        [](std::span<const float>){throw std::runtime_error("unexpected output");},
        [](const OfflineRenderProgress&){return false;}});
    CHECK(!immediate.completed&&immediate.frames_written==0);
    bool threw=false;std::size_t writes=0;
    try{(void)render_master_range(config,make_graph(disk),0,18001,{
        [&](std::span<const float>){++writes;}});}catch(const std::exception&){threw=true;}
    CHECK(threw&&writes==0); // failed first read, never substitute silence
}
void sends() {
    auto asset = std::make_shared<AudioData>(); asset->channels = 1; asset->samples.assign(16384,0.25f);
    RenderGraph graph; graph.mixer = {{0.5f,0,false,false},{0.5f,0,false,false},{},{}};
    graph.buses = {false,true,true,false}; graph.outputs = {no_mixer_track,no_mixer_track,1,no_mixer_track};
    graph.sends = {{{1,0.5f,true},{2,0.25f,false}},{},{},{}};
    graph.voices = {{asset,0,0,16384,{{0,0,1},{0,1,1}}}}; graph.voices.front().mixer_track = 0;
    AudioEngine engine; engine.prepare({48000,0,2,512},graph); CHECK(engine.enqueue({ControlKind::play}));
    std::array<float,1024> out{};
    allocation_check::count = 0; allocation_check::enabled = true; engine.process(nullptr,out.data(),512); allocation_check::enabled = false;
    CHECK(allocation_check::count == 0 && out[0] == 0.203125f);
    {
        auto automated=graph;automated.track_automation.resize(4);
        auto& lanes=automated.track_automation.front();
        lanes.sends[0]={{0,1},{512,0}};lanes.sends[1]={{0,.5f}};
        engine.prepare({48000,0,2,512},automated);
        CHECK(engine.enqueue({ControlKind::loop,0,512}));CHECK(engine.enqueue({ControlKind::play}));
        for(int pass=0;pass<2;++pass){
            allocation_check::count=0;allocation_check::enabled=true;
            engine.process(nullptr,out.data(),512);allocation_check::enabled=false;
            CHECK(allocation_check::count==0);
            for(int i=0;i<512;++i)CHECK(std::abs(out[i*2]-(.15625f+.125f*(1.f-i/512.f)))<1e-6f);
        }
        CHECK(engine.enqueue({ControlKind::seek,256}));engine.process(nullptr,out.data(),128);
        CHECK(std::abs(out[0]-.21875f)<1e-6f);
        engine.prepare({48000,0,2,512},graph);CHECK(engine.enqueue({ControlKind::play}));engine.process(nullptr,out.data(),512);
    }
    CHECK(out[0] == 0.203125f); // dry .125 + return (.125 + .03125)*.5
    MixerUpdate update; update.count=4; std::copy(graph.mixer.begin(),graph.mixer.end(),update.tracks.begin());
    update.send_gains[0] = {0.5f,0.25f}; update.tracks[0].gain=0; CHECK(engine.enqueue_mix(update)); engine.process(nullptr,out.data(),512);
    CHECK(out[1022] == 0.0625f); // pre remains; post and dry follow zero fader
    update.tracks[0].mute=true; CHECK(engine.enqueue_mix(update)); engine.process(nullptr,out.data(),512); CHECK(out[1022] == 0);
    update.tracks[0].mute=false; update.tracks[0].gain=0.5f; update.tracks[1].solo=true;
    CHECK(engine.enqueue_mix(update)); engine.process(nullptr,out.data(),512); CHECK(out[1022] == 0.203125f);
    update.tracks[1].mute=true; CHECK(engine.enqueue_mix(update)); engine.process(nullptr,out.data(),512); CHECK(out[1022] == 0.203125f); // explicit bus solo overrides its own mute
    update.tracks[1].mute=false; update.send_gains[0][0]=0; CHECK(engine.enqueue_mix(update)); engine.process(nullptr,out.data(),512); CHECK(out[1022] == 0.140625f);
    update.send_gains[0][0]=std::numeric_limits<float>::quiet_NaN(); CHECK(!engine.enqueue_mix(update));
    auto bad=graph; bad.sends[1]={{2,1,false}}; rejects([&] { engine.prepare({48000,0,2,512},bad); });
    bad=graph; bad.sends[0][0].destination=0; rejects([&] { engine.prepare({48000,0,2,512},bad); });
    bad=graph; bad.sends[0].push_back(bad.sends[0][0]); rejects([&] { engine.prepare({48000,0,2,512},bad); });
    graph.voices.clear(); graph.monitor={{0,0,1},{0,1,1}}; graph.monitor_track=0;
    engine.prepare({48000,1,2,512},graph); std::array<float,512> input{}; input.fill(0.25f); engine.process(input.data(),out.data(),512); CHECK(out[0] == 0.203125f);
}
void buses() {
    using namespace mrs; using namespace mrs::audio;
    auto a = std::make_shared<AudioData>(); a->channels = 1; a->samples.assign(8192,0.25f);
    auto b = std::make_shared<AudioData>(*a); b->samples.assign(8192,0.125f);
    RenderGraph graph;
    graph.mixer = {{0.5f,0,false,false},{0.5f,0,false,false},{},{},{}};
    graph.buses = {true,true,false,false,false};
    graph.outputs = {no_mixer_track,0,1,1,no_mixer_track};
    graph.voices = {{a,0,0,8192,{{0,0,1},{0,1,1}}},{b,0,0,8192,{{0,0,1},{0,1,1}}},{b,0,0,8192,{{0,0,1},{0,1,1}}}};
    for (std::size_t i=0; i<3; ++i) graph.voices[i].mixer_track = i+2;
    AudioEngine engine; engine.prepare({48000,1,2,512},graph); CHECK(engine.enqueue({ControlKind::play}));
    std::array<float,1024> output{};
    allocation_check::count = 0; allocation_check::enabled = true; engine.process(nullptr,output.data(),512); allocation_check::enabled = false;
    CHECK(allocation_check::count == 0 && output[0] == 0.21875f && output[1] == output[0]);
    const auto meters = engine.take_meters(); CHECK(meters.tracks[1].left == 0.1875f && meters.tracks[0].left == 0.09375f);
    MixerUpdate update; update.count = graph.mixer.size(); std::copy(graph.mixer.begin(),graph.mixer.end(),update.tracks.begin());
    update.tracks[1].solo = true; CHECK(engine.enqueue_mix(update)); engine.process(nullptr,output.data(),512);
    CHECK(output[1022] == 0.09375f); // bus solo admits all its inputs and output chain
    update.tracks[1].solo = false; update.tracks[2].solo = true; CHECK(engine.enqueue_mix(update));
    allocation_check::count = 0; allocation_check::enabled = true; engine.process(nullptr,output.data(),512); allocation_check::enabled = false;
    CHECK(allocation_check::count == 0 && output[1022] == 0.0625f); // track solo admits its buses, no siblings
    update.tracks[0].mute = true; CHECK(engine.enqueue_mix(update)); engine.process(nullptr,output.data(),512); CHECK(output[1022] == 0);
    update.tracks[0].mute = false; update.tracks[2].solo = false; update.tracks[1].pan = -1;
    CHECK(engine.enqueue_mix(update)); engine.process(nullptr,output.data(),512); CHECK(output[1022] == 0.21875f && output[1023] == 0.125f);
    auto invalid = graph; invalid.outputs[0] = 1; rejects([&] { engine.prepare({48000,1,2,512},invalid); });
    invalid = graph; invalid.outputs[1] = 2; rejects([&] { engine.prepare({48000,1,2,512},invalid); });
    invalid = graph; invalid.outputs.pop_back(); rejects([&] { engine.prepare({48000,1,2,512},invalid); });
    invalid = graph; invalid.voices[0].mixer_track = 0; rejects([&] { engine.prepare({48000,1,2,512},invalid); });
    // Stopped monitor also reaches the same subgroup chain.
    graph.voices.clear(); graph.monitor = {{0,0,1},{0,1,1}}; graph.monitor_track = 2;
    engine.prepare({48000,1,2,512},graph); std::array<float,512> input{}; input.fill(0.25f);
    engine.process(input.data(),output.data(),512); CHECK(output[0] == 0.0625f && output[1] == 0.0625f);
}
void mixer() {
    using namespace mrs; using namespace mrs::audio;
    auto data = std::make_shared<AudioData>(); data->channels = 2; data->samples.assign(4096*2,0.25f);
    RenderGraph graph;
    graph.voices = {{data,0,0,4096,{{0,0,1},{1,1,1}}},{data,0,0,4096,{{0,0,1},{1,1,1}}}};
    graph.voices[0].mixer_track = 0; graph.voices[1].mixer_track = 1;
    graph.mixer = {{1,-1,false,false},{2,1,false,false}}; graph.master_gain = 0.5f;
    AudioEngine engine; engine.prepare({48000,1,2,512},graph);
    std::array<float,1024> out{}; CHECK(engine.enqueue({ControlKind::play}));
    allocation_check::enabled = true; engine.process(nullptr,out.data(),512); allocation_check::enabled = false;
    CHECK(out[0] == 0.125f && out[1] == 0.25f);
    auto meters = engine.take_meters(); CHECK(meters.tracks[0].left == 0.25f && meters.tracks[0].right == 0);
    CHECK(meters.master.right == 0.25f && engine.take_meters().master.right == 0);
    MixerUpdate update; update.count = 2; update.tracks[0] = {1,0,false,true}; update.tracks[1] = {1,0,false,false};
    CHECK(engine.enqueue_mix(update)); engine.process(nullptr,out.data(),512);
    CHECK(out[1022] == 0.25f && out[1023] == 0.25f); // exclusive solo after ramp
    update.tracks[0].mute = true; CHECK(engine.enqueue_mix(update)); engine.process(nullptr,out.data(),512);
    CHECK(out[1022] == 0.25f && out[1023] == 0.25f); // explicit solo overrides stored mute
    update.tracks[0].solo = false; update.tracks[1].gain = 0.5f;
    CHECK(engine.enqueue_mix(update)); engine.process(nullptr,out.data(),512);
    CHECK(out[1022] == 0.125f && out[1023] == 0.125f); // clearing solo restores the stored mute
    update.tracks[0].solo = true; CHECK(engine.enqueue_mix(update)); engine.process(nullptr,out.data(),512);
    CHECK(out[1022] == 0.25f && out[1023] == 0.25f); // solo an already muted channel
    update.tracks[0] = {}; update.tracks[1] = {}; update.master_gain = 4;
    CHECK(engine.enqueue_mix(update)); engine.process(nullptr,out.data(),512);
    CHECK(out[1022] == 1 && engine.metrics().clipped_samples > 0 && engine.take_meters().master.left >= 2);
    update.count = max_mixer_tracks+1; CHECK(!engine.enqueue_mix(update)); update.count = 2;
    update.master_gain = std::numeric_limits<float>::quiet_NaN(); CHECK(!engine.enqueue_mix(update));
    update.master_gain = 1; update.tracks[0].pan = 2; CHECK(!engine.enqueue_mix(update)); update.tracks[0].pan = 0;
    for (int n=0; n<7; ++n) { CHECK(engine.enqueue_mix(update)); }
    CHECK(!engine.enqueue_mix(update));
    allocation_check::count = 0; allocation_check::enabled = true;
    engine.process(nullptr,out.data(),512); allocation_check::enabled = false; CHECK(allocation_check::count == 0);
    // Monitoring routes through a channel even when stopped; raw input is independent.
    graph.voices.clear(); graph.monitor = {{0,0,1},{0,1,1}}; graph.monitor_track = 0;
    graph.mixer = {{0.5f,-1,false,false}}; graph.master_gain = 0.5f;
    std::array<float,512> input{}; input.fill(0.4f); engine.prepare({48000,1,2,512},graph);
    engine.process(input.data(),out.data(),512); CHECK(std::abs(out[0]-0.1f)<0.00001f && out[1] == 0);
    graph.monitor_track = 2; rejects([&] { engine.prepare({48000,1,2,512},graph); });
    // Native track envelopes must be evaluated at the actual transport sample,
    // including stereo pan, seek, mute and the allocation-free worker path.
    RenderGraph automated;automated.mixer={{1,0,false,false}};
    automated.voices={{data,0,0,4096,{{0,0,1},{1,1,1}}}};automated.voices.front().mixer_track=0;
    automated.track_automation.resize(1);automated.track_automation[0].volume={{0,.5f},{512,1.f}};automated.track_automation[0].pan={{0,-1.f},{512,1.f}};
    engine.prepare({48000,0,2,512},automated);CHECK(engine.enqueue({ControlKind::play}));
    const auto allocations=allocation_check::count.load();allocation_check::enabled=true;engine.process(nullptr,out.data(),512);allocation_check::enabled=false;
    CHECK(allocation_check::count.load()==allocations);CHECK(std::abs(out[0]-.125f)<1e-6f&&out[1]==0);CHECK(std::abs(out[512]-.1875f)<1e-6f&&std::abs(out[513]-.1875f)<1e-6f);
    engine.process(nullptr,out.data(),512);CHECK(out[0]==0&&std::abs(out[1]-.25f)<1e-6f);
    MixerUpdate mute;mute.count=1;mute.tracks[0].mute=true;CHECK(engine.enqueue_mix(mute));engine.process(nullptr,out.data(),512);CHECK(out[1022]==0&&out[1023]==0);
    engine.prepare({48000,0,2,512},automated);CHECK(engine.enqueue({ControlKind::play}));std::array<float,1024> scratch{},master{};
    CHECK(engine.render_master_block(scratch,master));CHECK(std::abs(master[0]-.125f)<1e-6f&&std::abs(master[512]-.1875f)<1e-6f&&std::abs(master[513]-.1875f)<1e-6f);
    automated.track_automation[0].volume[0].bend=.03125f;automated.track_automation[0].pan[0].bend=.125f;
    engine.prepare({48000,0,2,512},automated);CHECK(engine.enqueue({ControlKind::play}));
    const auto curveAllocations=allocation_check::count.load();allocation_check::enabled=true;engine.process(nullptr,out.data(),512);allocation_check::enabled=false;
    CHECK(allocation_check::count.load()==curveAllocations);CHECK(std::abs(out[512]-.234375f)<1e-6f&&std::abs(out[513]-.3125f)<1e-6f);
    engine.prepare({48000,0,2,512},automated);CHECK(engine.enqueue({ControlKind::play}));CHECK(engine.render_master_block(scratch,master));CHECK(std::abs(master[512]-.234375f)<1e-6f&&std::abs(master[513]-.3125f)<1e-6f);
    const auto volumeTarget=TrackAutomationTarget::volume;
    const auto slopeBelow=(automation_fraction(volumeTarget,1.)-automation_fraction(volumeTarget,.99999))*1e5;
    const auto slopeAbove=(automation_fraction(volumeTarget,1.00001)-automation_fraction(volumeTarget,1.))*1e5;
    CHECK(std::abs(slopeBelow-slopeAbove)<1e-5);
    for(float x:{.15f,.5f,.85f}){
        // Independent parametric reference, including a saturated control.
        for(int j=0;j<=100;++j){
            const auto u=j/100.,w=2*u*(1-u),t=w*x+u*u;
            const auto v=track_automation_curve(volumeTarget,0,1,1,t,x);
            CHECK(std::abs(automation_fraction(volumeTarget,v)-(w+.5*u*u))<1e-10);
        }
        automated.track_automation[0].volume[0]={0,.5f,.42f,x};
        automated.track_automation[0].pan[0]={0,-1.f,.12f,x};
        engine.prepare({48000,0,2,512},automated);CHECK(engine.enqueue({ControlKind::play}));
        const auto count=allocation_check::count.load();allocation_check::enabled=true;
        engine.process(nullptr,out.data(),512);allocation_check::enabled=false;
        CHECK(allocation_check::count.load()==count);
        engine.prepare({48000,0,2,512},automated);CHECK(engine.enqueue({ControlKind::play}));
        CHECK(engine.render_master_block(scratch,master));
        for(int i=0;i<512;++i){
            const auto v=track_automation_curve(TrackAutomationTarget::volume,.5,1,.42f,i/512.,x);
            const auto pan=track_automation_curve(TrackAutomationTarget::pan,-1,1,.12f,i/512.,x);
            CHECK(std::abs(out[2*i]-.25*v*(1-std::max(0.,pan)))<1e-6);
            CHECK(std::abs(out[2*i+1]-.25*v*(1+std::min(0.,pan)))<1e-6);
            CHECK(out[2*i]==master[2*i]&&out[2*i+1]==master[2*i+1]);
        }
    }
    {
        using namespace mrs::processing;
        const auto state=std::make_shared<const GraphState>(demo_graph());
        auto fx=std::make_shared<PreparedGraph>(GraphSnapshot{state,0,false,false},ProcessConfig{48000,2,512});
        PluginEnvelope volume{{TrackAutomationTarget::plugin,state->nodes.front().id,0},1,{{0,0},{73,1},{109,0}}};
        const auto lanes=std::span<const PluginEnvelope>(&volume,1);
        out.fill(.25f);allocation_check::count=0;allocation_check::enabled=true;
        fx->process(out.data(),128,0,true,120,0,{}, {},lanes);
        allocation_check::enabled=false;CHECK(allocation_check::count==0);
        CHECK(out[144]==0&&out[146]==1&&out[216]==1&&out[218]==0);
        out.fill(.25f);fx->process(out.data(),128,74,true,120,0,{}, {},lanes);
        CHECK(out[0]==1&&out[70]==0);
        out.fill(.25f);fx->process(out.data(),128,0,false);
        CHECK(out[0]==.125f);
        volume.steps=0;volume.points={{0,.1f,.35f,.2f},{128,.75f}};
        out.fill(.25f);allocation_check::count=0;allocation_check::enabled=true;
        fx->process(out.data(),128,0,true,120,0,{}, {},lanes);
        allocation_check::enabled=false;CHECK(allocation_check::count==0);
        for(int i=0;i<128;++i)CHECK(std::abs(out[i*2]-automation_bezier(.1,.75,.35,.2,i/128.))<1e-6);
        CHECK(fx->capture().nodes.front().parameters.front().value==.5f);
        // Clip scope overrides only inside its half-open interval.
        volume.points={{0,.25f}};
        volume.clips={{32,96,{{32,.75f},{95,.75f}}}};
        volume.intervals={{32,96,0}};
        out.fill(.25f);allocation_check::count=0;allocation_check::enabled=true;
        fx->process(out.data(),128,0,true,120,0,{}, {},lanes);
        allocation_check::enabled=false;CHECK(allocation_check::count==0);
        CHECK(std::abs(out[0]-.25f)<1e-6&&std::abs(out[62]-.25f)<1e-6);
        CHECK(std::abs(out[64]-.75f)<1e-6&&std::abs(out[190]-.75f)<1e-6);
        CHECK(std::abs(out[192]-.25f)<1e-6&&std::abs(out[254]-.25f)<1e-6);
        volume.points.clear();out.fill(.25f);
        fx->process(out.data(),128,0,true,120,0,{}, {},lanes);
        CHECK(std::abs(out[0]-.125f)<1e-6&&std::abs(out[64]-.75f)<1e-6&&std::abs(out[192]-.125f)<1e-6);
        out.fill(.25f);fx->process(out.data(),128,96,true,120,0,{}, {},lanes);
        CHECK(std::abs(out[0]-.125f)<1e-6);
        // Prepare overlapping clips off the callback; newest onset wins, then restore.
        auto project=demo_project();
        const auto track=project.tracks.front().id;
        NativeInsert insert;insert.id=state->nodes.front().id;
        project.tracks.front().inserts={insert};
        auto& first=project.clips.front();
        first.start=100;first.length=100;first.source_offset=20;
        TrackAutomationLane lane;lane.target=volume.target;lane.points={{20,.2f},{120,.8f}};
        first.automation={lane};
        auto second=first;second.id=new_id();second.start=140;second.length=20;second.automation.front().points={{20,.6f}};
        project.clips.push_back(second);
        auto muted=second;muted.id=new_id();muted.start=150;muted.muted=true;
        project.clips.push_back(muted);
        const auto prepared=compile_track_automation(project,std::span<const Id>(&track,1));
        const auto& scoped=prepared.front().plugins.front();
        CHECK(scoped.clips.size()==2&&scoped.intervals.size()==3);
        CHECK(scoped.at(99).empty()&&scoped.at(100).front().sample==100&&scoped.at(139).size()==2);
        CHECK(scoped.at(140).front().value==.6f&&scoped.at(159).front().value==.6f);
        CHECK(scoped.at(160).size()==2&&scoped.at(200).empty());
    }
    {
        using namespace mrs::processing;
        struct MappingProbe final:IProcessor {
            MidiBuffer& seen;explicit MappingProbe(MidiBuffer& events):seen(events){}
            std::vector<ParameterInfo> parameters() const override{return {{0,0,1,.5f,true,"Gain"}};}
            void prepare(ProcessConfig) override{}
            void restore(const PluginState&) override{}
            PluginState capture() const override{return {};}
            bool set_parameter(std::uint32_t,float) noexcept override{return true;}
            std::optional<float> parameter_value(std::uint32_t) const noexcept override{return .5f;}
            std::optional<std::uint32_t> mapped_midi_parameter(const MidiEvent& m) const noexcept override {
                if(m.kind==MidiKind::cc&&m.channel==0&&m.data1==1)return 0;
                return std::nullopt;
            }
            std::uint32_t latency() const noexcept override{return 0;}
            bool live_safe() const noexcept override{return true;}
            void warm() override{}
            void reset() noexcept override{}
            void process(ProcessBlock b) noexcept override{seen.clear();for(const auto& e:b.midi)(void)seen.push(e);}
        };
        MidiBuffer seen;
        const auto state=std::make_shared<const GraphState>(demo_graph());
        ProcessConfig config{48000,2,512};config.instrument=true;
        auto synth=std::make_shared<PreparedGraph>(GraphSnapshot{state,0,false,false},config,[&](const auto&){return std::make_unique<MappingProbe>(seen);});
        PluginEnvelope volume{{TrackAutomationTarget::plugin,state->nodes.front().id,0},0,{}};
        volume.clips={{32,96,{{32,.75f},{95,.75f}}}};volume.intervals={{32,96,0}};
        const std::array<MidiEvent,6> incoming{{{16,MidiKind::cc,0,1,100},{32,MidiKind::cc,0,1,100},
            {48,MidiKind::cc,1,1,100},{64,MidiKind::cc,0,11,100},{72,MidiKind::cc,0,123,0},{96,MidiKind::cc,0,1,100}}};
        allocation_check::count=0;allocation_check::enabled=true;
        synth->process(out.data(),128,0,true,120,0,incoming,{},std::span<const PluginEnvelope>(&volume,1));
        allocation_check::enabled=false;CHECK(allocation_check::count==0);
        CHECK(seen.size==5&&seen.events[0]==incoming[0]&&seen.events[1]==incoming[2]&&seen.events[4]==incoming[5]);
        synth->process(out.data(),128,0,false,120,0,incoming);
        CHECK(seen.size==incoming.size());
    }
    // The existing mixer queue carries a bounded temporary Write override.
    automated.track_automation[0].volume={{0,.5f}};automated.track_automation[0].pan={{0,0.f}};
    engine.prepare({48000,0,2,512},automated);CHECK(engine.enqueue({ControlKind::play}));
    MixerUpdate live;live.count=1;live.tracks[0].gain=1;live.tracks[0].pan=-.5f;live.automation_write[0]=3;
    CHECK(engine.enqueue_mix(live));const auto beforeWrite=allocation_check::count.load();
    allocation_check::enabled=true;engine.process(nullptr,out.data(),512);allocation_check::enabled=false;
    CHECK(allocation_check::count.load()==beforeWrite);
    CHECK(std::abs(out[1022]-.25f)<1e-6f&&std::abs(out[1023]-.125f)<1e-6f);
    live.automation_write[0]=0;CHECK(engine.enqueue_mix(live));engine.process(nullptr,out.data(),512);
    CHECK(std::abs(out[1022]-.125f)<1e-6f&&std::abs(out[1023]-.125f)<1e-6f);
    automated.track_automation.clear();engine.prepare({48000,0,2,512},automated);CHECK(engine.enqueue({ControlKind::play}));engine.process(nullptr,out.data(),512);CHECK(out[0]==.25f&&out[1]==.25f);
}


void pdc() {
    using namespace mrs::processing;
    const auto prepared=[](std::uint32_t latency,std::uint32_t block){auto state=demo_graph();state.nodes.front().parameters.clear();return std::make_shared<PreparedGraph>(GraphSnapshot{std::make_shared<const GraphState>(state),0,false,false},ProcessConfig{48000,2,block},[latency](const auto&){return std::make_unique<LatencyFixture>(latency);});};
    RenderGraph graph;graph.mixer.resize(4);graph.buses={false,false,true,false};graph.outputs={no_mixer_track,no_mixer_track,no_mixer_track,no_mixer_track};
    graph.sends={{{2,1,false}},{{2,1,true}},{},{}};graph.hardware_outputs={{},{},{},{1}};graph.master_outputs={0};
    graph.inserts={prepared(7,17),{},prepared(23,17),prepared(5,17)};graph.master_inserts=prepared(11,128);
    graph.monitor={{0,0,1,0},{0,1,1,0},{0,0,1,1},{0,1,1,1},{0,0,1,3},{0,1,1,3}};graph.input_monitoring={true,true,false,true};
    AudioEngine engine;engine.prepare({48000,1,2,128},graph);CHECK(engine.compensation().output==41&&engine.compensation().track_paths==std::vector<std::uint64_t>({7,0,30,5}));
    std::array<float,128> in{};std::array<float,256> out{};std::size_t position=0;const auto before=allocation_check::count.load();
    while(position<400){const auto frames=static_cast<std::uint32_t>(std::min<std::size_t>(1+position%127,400-position));in.fill(0);if(!position)in[0]=.1f;
        allocation_check::enabled=true;engine.process(in.data(),out.data(),frames);allocation_check::enabled=false;
        for(std::uint32_t f=0;f<frames;++f){CHECK(std::abs(out[f*2]-(position+f==41?.4f:0.f))<1e-6f);CHECK(std::abs(out[f*2+1]-(position+f==41?.1f:0.f))<1e-6f);}position+=frames;}
    CHECK(allocation_check::count.load()==before);
    in.fill(0);in[0]=.1f;engine.process(in.data(),out.data(),1);CHECK(engine.enqueue({ControlKind::stop}));in.fill(0);engine.process(in.data(),out.data(),128);for(float sample:out)CHECK(sample==0);
    position=0;while(position<300){const auto frames=static_cast<std::uint32_t>(std::min<std::size_t>(1+position%127,300-position));for(std::uint32_t f=0;f<frames;++f)in[f]=static_cast<float>(.05*std::sin((position+f)*.13));engine.process(in.data(),out.data(),frames);
        for(std::uint32_t f=0;f<frames;++f){const float expected=position+f<41?0.f:static_cast<float>(.05*std::sin((position+f-41)*.13));CHECK(std::abs(out[f*2]-expected*4)<1e-6f);CHECK(std::abs(out[f*2+1]-expected)<1e-6f);}position+=frames;}
    auto oversized=graph;oversized.master_inserts=prepared(262140,128);rejects([&]{engine.prepare({48000,1,2,128},oversized);});
    RenderGraph many;many.mixer.resize(40);many.inserts.resize(40);many.inserts[0]=prepared(262144,128);rejects([&]{engine.prepare({48000,1,2,128},many);});
    // The capture tap remains at raw input, before any DSP/PDC delay.
    TempFile file;auto recorder=std::make_shared<Recorder>(file.path,48000,0);
    graph.recording=recorder;engine.prepare({48000,1,2,128},graph);CHECK(engine.enqueue({ControlKind::play}));in.fill(0);in[0]=.1f;
    engine.process(in.data(),out.data(),128);CHECK(recorder->status().frames==128);engine.prepare({48000,0,2,128},{});CHECK(recorder->finish().frames==128);
    const auto raw=load_wav(file.path);CHECK(std::abs(raw.samples.front()-.1f)<1e-6f);for(std::size_t i=1;i<raw.samples.size();++i)CHECK(raw.samples[i]==0);
}
void inserts() {
    using namespace mrs::processing;
    const auto prepared=[](float gain,std::uint32_t block) {
        NativeInsert insert;insert.id=new_id();insert.kind=InsertKind::gain;insert.gain=gain;
        const std::array<NativeInsert,1> fx{insert};
        auto saved=std::make_shared<const GraphState>(insert_graph(fx));
        return std::make_shared<PreparedGraph>(GraphSnapshot{saved,0,false,false},ProcessConfig{48000,2,block});
    };
    RenderGraph graph; graph.mixer={{1,0,false,false},{1,0,false,false}}; graph.buses={false,true}; graph.outputs={1,no_mixer_track};
    graph.monitor={{0,0,1,0},{0,1,1,0}}; graph.input_monitoring={true,false}; graph.inserts={prepared(.5f,1),prepared(.5f,1)}; graph.master_inserts=prepared(.5f,128);
    AudioEngine engine; engine.prepare({48000,1,2,128},graph); std::array<float,128> in{}; in.fill(.4f); std::array<float,256> out{};
    const auto before=allocation_check::count.load(); allocation_check::enabled=true; engine.process(in.data(),out.data(),128); allocation_check::enabled=false;
    CHECK(allocation_check::count.load()==before); CHECK(std::abs(out[0]-.05f)<1e-6f && out[0]==out[1]);
    graph.hardware_outputs={{},{1}}; engine.prepare({48000,1,2,128},graph); engine.process(in.data(),out.data(),128);
    CHECK(out[0]==0 && std::abs(out[1]-.1f)<1e-6f); // direct bus bypasses Master inserts
    graph.inserts.pop_back(); rejects([&] { engine.prepare({48000,1,2,128},graph); });
}

void insert_switch() {
    using namespace mrs::processing;
    const auto gainGraph=[](float gain) {
        NativeInsert insert;insert.id=new_id();insert.kind=InsertKind::gain;insert.gain=gain;
        const std::array<NativeInsert,1> fx{insert};
        auto saved=std::make_shared<const GraphState>(insert_graph(fx));
        return std::make_shared<PreparedGraph>(GraphSnapshot{saved,0,false,false},ProcessConfig{48000,2,8});
    };
    std::vector<float> samples(512);
    for(std::size_t i=0;i<samples.size();++i)samples[i]=i%2?0.2f:0.1f;
    auto asset=std::make_shared<const AudioData>(AudioData{48000,2,std::move(samples)});
    RenderGraph graph;graph.mixer={{1,0,false,false}};
    Voice voice{asset,0,0,256,{{0,0,1},{1,1,1}}};voice.mixer_track=0;graph.voices={voice};
    graph.inserts={gainGraph(.5f)};
    AudioEngine engine;engine.prepare({48000,0,2,8},graph,{PlaybackState::paused,0,std::nullopt});
    CHECK(engine.enqueue({ControlKind::play}));
    std::array<float,16> out{};
    engine.process(nullptr,out.data(),4);
    CHECK(std::abs(out[0]-.05f)<1e-6f);
    auto head=engine.state();CHECK(head.sample==4&&head.playback==PlaybackState::playing);
    // #375: a prepared chain is adopted at the next block boundary. The
    // callback swaps storage without allocation and keeps the transport head.
    auto next=gainGraph(.25f);
    auto transition=engine.prepare_insert_switch({{0,next}});
    CHECK(engine.stage_insert_switch(transition));
    CHECK(engine.insert_switch_phase(transition)==AudioEngine::TransitionPhase::pending);
    allocation_check::count=0;allocation_check::enabled=true;
    engine.process(nullptr,out.data(),4);
    allocation_check::enabled=false;
    CHECK(allocation_check::count==0);
    CHECK(std::abs(out[0]-.025f)<1e-6f);
    CHECK(engine.insert_switch_phase(transition)==AudioEngine::TransitionPhase::adopted);
    CHECK(engine.acknowledge_insert_switch(transition));
    CHECK(engine.state().sample==8&&engine.state().playback==PlaybackState::playing);
    CHECK(engine.compensation().track_paths.size()==1);
    // A cancelled handoff keeps the audible chain.
    auto cancelled=gainGraph(.125f);
    auto rejected=engine.prepare_insert_switch({{0,cancelled}});
    CHECK(engine.stage_insert_switch(rejected));
    CHECK(engine.cancel_insert_switch(rejected));
    engine.process(nullptr,out.data(),4);
    CHECK(std::abs(out[0]-.025f)<1e-6f);
    rejects([&]{engine.prepare_insert_switch({});});
    rejects([&]{engine.prepare_insert_switch({{9,gainGraph(.5f)}});});
    // The same handoff republishes the PDC plan for the new chain.
    auto delayedState=demo_graph();delayedState.nodes.front().parameters.clear();
    auto delayed=std::make_shared<PreparedGraph>(
        GraphSnapshot{std::make_shared<const GraphState>(delayedState),0,false,false},
        ProcessConfig{48000,2,8},[](const auto&){return std::make_unique<LatencyFixture>(7);});
    auto pdcTransition=engine.prepare_insert_switch({{0,delayed}});
    CHECK(engine.stage_insert_switch(pdcTransition));
    engine.process(nullptr,out.data(),4);
    CHECK(engine.acknowledge_insert_switch(pdcTransition));
    CHECK(engine.compensation().track_paths[0]==7);
}
void callback_blocks(){
    using namespace mrs::processing;
    struct Observed {std::array<std::uint32_t,32> frames{};std::array<Sample,32> positions{};std::size_t calls{};unsigned fp_mode{};} observed;
    struct Probe final:IProcessor {
        Observed& seen;explicit Probe(Observed& s):seen(s){}
        std::vector<ParameterInfo> parameters() const override{return {};}
        void prepare(ProcessConfig) override{}
        void restore(const PluginState&) override{}
        PluginState capture() const override{return {};}
        bool set_parameter(std::uint32_t,float) noexcept override{return false;}
        std::optional<float> parameter_value(std::uint32_t) const noexcept override{return {};}
        std::uint32_t latency() const noexcept override{return 0;}
        bool live_safe() const noexcept override{return true;}
        void warm() override{}
        void reset() noexcept override{}
        void process(ProcessBlock b) noexcept override{if(seen.calls<seen.frames.size()){seen.frames[seen.calls]=b.frames;seen.positions[seen.calls]=b.position;}++seen.calls;
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
            seen.fp_mode=_mm_getcsr();
#endif
        }
    };
    auto saved=demo_graph();saved.nodes.front().parameters.clear();const auto state=std::make_shared<const GraphState>(saved);
    auto chain=std::make_shared<PreparedGraph>(GraphSnapshot{state,0,false,false},ProcessConfig{48000,2,256},[&](const auto&){return std::make_unique<Probe>(observed);});
    RenderGraph graph;graph.mixer.resize(1);graph.inserts={chain};
    AudioEngine engine;engine.prepare({48000,0,2,8192,128},graph);
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
    const auto original_mode=_mm_getcsr();_mm_setcsr(original_mode&~0x8040U);const auto caller_mode=_mm_getcsr();
#endif
    std::array<float,1024> audio{};const auto allocations=allocation_check::count.load();allocation_check::enabled=true;
    engine.process(nullptr,audio.data(),128);allocation_check::enabled=false;
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
    CHECK((observed.fp_mode&0x8040U)==0x8040U&&_mm_getcsr()==caller_mode);_mm_setcsr(original_mode);
#endif
    CHECK(observed.calls==1&&observed.frames[0]==128&&allocation_check::count.load()==allocations);
    observed={};engine.prepare({48000,0,2,8192,256},graph);engine.process(nullptr,audio.data(),256);CHECK(observed.calls==1&&observed.frames[0]==256);
    observed={};engine.prepare({48000,0,2,8192,128},graph);engine.process(nullptr,audio.data(),299);CHECK(observed.calls==3&&observed.frames[0]==128&&observed.frames[1]==128&&observed.frames[2]==43);
    observed={};engine.prepare({48000,0,2,8192,128},graph,{PlaybackState::paused,10,LoopRange{10,27}});
    CHECK(engine.enqueue({ControlKind::play}));engine.process(nullptr,audio.data(),128);
    CHECK(observed.calls==8&&observed.frames[0]==17&&observed.frames[7]==9);
    for(std::size_t i=0;i<observed.calls;++i)CHECK(observed.positions[i]==10);
    CHECK(engine.state().sample==19);
    rejects([&]{engine.prepare({48000,0,2,128,256},graph);});
    RenderGraph oversized;oversized.mixer.resize(max_mixer_tracks);
    rejects([&]{engine.prepare({48000,0,max_channels,65536},oversized);});
}

void multi_input() {
    TempFile mono, stereo;
    auto first=std::make_shared<Recorder>(mono.path,48000,100,std::vector<std::uint32_t>{2});
    auto second=std::make_shared<Recorder>(stereo.path,48000,100,std::vector<std::uint32_t>{0,1});
    RenderGraph graph; graph.recordings={first,second}; graph.mixer={{1,0,false,false},{1,0,false,false}};
    graph.monitor={{2,0,1,0},{2,1,1,0},{0,0,1,1},{1,1,1,1}};
    graph.input_monitoring={false,true};
    AudioEngine engine; engine.prepare({48000,3,2,8},graph,{PlaybackState::paused,100,{}});
    std::array<float,12> in{.1f,.6f,.8f, .2f,.5f,.7f, .3f,.4f,.6f, .4f,.3f,.5f};
    std::array<float,8> out{};
    engine.process(in.data(),out.data(),4); CHECK(first->status().frames == 0 && out[0] == .1f && out[1] == .6f);
    CHECK(engine.enqueue({ControlKind::play}));
    const auto allocations=allocation_check::count.load(); allocation_check::enabled=true;
    engine.process(in.data(),out.data(),4); allocation_check::enabled=false;
    CHECK(allocation_check::count.load() == allocations);
    CHECK(first->status().frames == 4 && second->status().frames == 4);
    const auto peaks=engine.take_meters(); CHECK(peaks.tracks[1].left == .4f && peaks.tracks[1].right == .6f);
    MixerUpdate update; update.count=2; update.tracks[0]={0,0,true,false}; update.tracks[1]={0,0,true,false}; update.master_gain=0;
    CHECK(engine.enqueue_mix(update)); engine.process(in.data(),out.data(),4);
    CHECK(first->status().frames == 8 && second->status().frames == 8);
    engine.prepare({48000,0,2,8},{});
    CHECK(first->finish().frames == 8 && second->finish().frames == 8);
    const auto stereoPreview=second->preview();CHECK(stereoPreview&&stereoPreview->frames==8&&stereoPreview->channels==2&&stereoPreview->peaks.size()==2);
    CHECK(stereoPreview->peaks[0].minimum==.1f&&stereoPreview->peaks[0].maximum==.4f&&stereoPreview->peaks[1].minimum==.3f&&stereoPreview->peaks[1].maximum==.6f);
    const auto a=load_wav(mono.path), b=load_wav(stereo.path);
    CHECK(a.channels == 1 && b.channels == 2 && a.frames() == b.frames());
    for (std::size_t f=0; f<8; ++f) {
        CHECK(a.samples[f] == in[(f%4)*3+2]);
        CHECK(b.samples[f*2] == in[(f%4)*3] && b.samples[f*2+1] == in[(f%4)*3+1]);
    }
    TempFile bad; auto invalid=std::make_shared<Recorder>(bad.path,48000,0,std::vector<std::uint32_t>{1,2});
    RenderGraph capture; capture.recordings={invalid}; rejects([&] { engine.prepare({48000,2,2,8},capture); });
    capture.recordings={invalid,invalid}; rejects([&] { engine.prepare({48000,3,2,8},capture); });
    CHECK(invalid->finish().frames == 0 && !std::filesystem::exists(bad.path));
    TempFile dropout; Recorder pair(dropout.path,48000,0,{0,1});
    pair.capture(in.data(),3,4,0); pair.capture(nullptr,3,4,4); CHECK(pair.finish().frames == 4);
    CHECK(load_wav(dropout.path).channels == 2);
}
void stop_anchor() {
    AudioEngine engine; engine.prepare({48000,0,2,8},{}); std::array<float,8> out{};
    CHECK(engine.enqueue({ControlKind::seek,100})); CHECK(engine.enqueue({ControlKind::play}));
    engine.process(nullptr,out.data(),4); CHECK(engine.state().sample == 104 && engine.state().play_start == 100);
    CHECK(engine.enqueue({ControlKind::play})); engine.process(nullptr,out.data(),4);
    CHECK(engine.enqueue({ControlKind::stop})); engine.process(nullptr,out.data(),4);
    CHECK(engine.state().sample == 100 && engine.state().playback == PlaybackState::stopped);
    CHECK(engine.enqueue({ControlKind::play})); engine.process(nullptr,out.data(),4);
    CHECK(engine.enqueue({ControlKind::pause})); engine.process(nullptr,out.data(),4);
    CHECK(engine.state().sample == 104);
    engine.prepare({48000,0,2,8},{},engine.state()); // graph rebuild must retain the anchor
    CHECK(engine.enqueue({ControlKind::stop})); engine.process(nullptr,out.data(),4); CHECK(engine.state().sample == 100);
    CHECK(engine.enqueue({ControlKind::seek,200})); CHECK(engine.enqueue({ControlKind::loop,200,204}));
    CHECK(engine.enqueue({ControlKind::play})); engine.process(nullptr,out.data(),4);
    CHECK(engine.state().sample == 200);
    CHECK(engine.enqueue({ControlKind::stop})); engine.process(nullptr,out.data(),4); CHECK(engine.state().sample == 200);
    CHECK(engine.enqueue({ControlKind::loop,0,0})); CHECK(engine.enqueue({ControlKind::prepared_seek,300}));
    CHECK(engine.enqueue({ControlKind::play})); engine.process(nullptr,out.data(),4); CHECK(engine.state().play_start == 300);
    CHECK(engine.enqueue({ControlKind::stop})); engine.process(nullptr,out.data(),4); CHECK(engine.state().sample == 300);
    rejects([&] { engine.prepare({48000,0,2,8},{},{PlaybackState::paused,0,{},-1}); });
}

void metronome(){
    for(const auto rate:{44100U,48000U,96000U}){
        TimeMap map;map.tempos={{0,123},{4*ppq,91}};map.meters={{1,3,4},{3,5,8}};Timeline time(map,rate);
        Metronome click;click.prepare(map,rate);const auto end=time.to_samples(9*ppq);
        std::vector<Sample> starts;bool active=false;float first_peak=0,second_peak=0;
        allocation_check::count=0;allocation_check::enabled=true;
        for(Sample i=0;i<end;++i){const auto value=click.sample(i,true,true,.5f);const bool nonzero=std::abs(value)>1e-7f;
            // Onset has a zero first sample and half-ms attack; use expected beat windows.
            if(i<static_cast<Sample>(rate/40))first_peak=std::max(first_peak,std::abs(value));
            if(i>=time.to_samples(ppq)&&i<time.to_samples(ppq)+rate/40)second_peak=std::max(second_peak,std::abs(value));
            if(nonzero&&!active){allocation_check::enabled=false;starts.push_back(i);allocation_check::enabled=true;}active=nonzero;
        }
        allocation_check::enabled=false;CHECK(allocation_check::count==0);CHECK(first_peak>second_peak*1.2f);
        for(const Tick tick:{Tick{0},ppq,2*ppq,3*ppq,4*ppq,5*ppq,6*ppq,6*ppq+ppq/2,7*ppq,7*ppq+ppq/2,8*ppq,8*ppq+ppq/2}){
            click.reset();const auto at=time.to_samples(tick);CHECK(click.sample(at,true,true,.5f)==0);CHECK(std::abs(click.sample(at+1,true,true,.5f))>0);
        }
        CHECK(click.sample(end,false,true,1)==0);
    }
    // Direct Click bypasses Master, respects physical stream mapping, allocates nothing,
    // follows shared seek/loop, and uses the same route during count-in.
    {
        AudioEngine routed;
        RenderGraph graph;
        graph.master_outputs={0,1}; graph.master_gain=0;
        graph.click.playback=true; graph.click.output_left=2; graph.click.output_right=3;
        routed.prepare({48000,0,4,128},graph,{PlaybackState::paused,0,std::nullopt});
        CHECK(routed.enqueue({ControlKind::play}));
        std::array<float,512> out{};
        allocation_check::count=0; allocation_check::enabled=true;
        routed.process(nullptr,out.data(),128);
        allocation_check::enabled=false;
        CHECK(allocation_check::count==0);
        float direct=0;
        for(std::size_t i=0;i<128;++i){CHECK(out[i*4]==0&&out[i*4+1]==0);CHECK(out[i*4+2]==out[i*4+3]);direct=std::max(direct,std::abs(out[i*4+2]));}
        CHECK(direct>.01f);
        CHECK(routed.enqueue({ControlKind::seek,0}));
        std::array<float,512> again{};routed.process(nullptr,again.data(),128);CHECK(out==again);
        auto settings=graph.click;settings.output_right=-1;
        CHECK(routed.enqueue({ControlKind::click,settings.control_flags(),settings.level}));
        CHECK(routed.enqueue({ControlKind::seek,0}));routed.process(nullptr,out.data(),128);
        for(std::size_t i=0;i<128;++i)CHECK(out[i*4]==0&&out[i*4+1]==0&&out[i*4+3]==0);
        settings.playback=false;CHECK(routed.enqueue({ControlKind::click,settings.control_flags(),settings.level}));
        routed.process(nullptr,out.data(),128);CHECK(std::all_of(out.begin(),out.end(),[](float value){return value==0;}));
        graph.count_frames=256;graph.count_beat_frames=24000;graph.count_beats=4;
        routed.prepare({48000,0,4,128},graph,{PlaybackState::paused,0,std::nullopt});
        CHECK(routed.enqueue({ControlKind::play}));routed.process(nullptr,out.data(),128);
        for(std::size_t i=0;i<128;++i)CHECK(out[i*4]==0&&out[i*4+1]==0&&out[i*4+2]==out[i*4+3]);
        CHECK(std::any_of(out.begin(),out.end(),[](float value){return std::abs(value)>.01f;}));
        graph.click.output_left=4;bool rejected=false;try{routed.prepare({48000,0,4,128},graph);}catch(const std::invalid_argument&){rejected=true;}CHECK(rejected);
    }
    TempFile count_file,cancel_file;auto recorder=std::make_shared<Recorder>(count_file.path,48000,500);
    RenderGraph graph;graph.recordings={recorder};graph.click.recording=true;graph.count_frames=193;graph.count_beat_frames=48.25;graph.count_beats=4;
    AudioEngine engine;engine.prepare({48000,1,2,256},graph,{PlaybackState::paused,500,std::nullopt});std::array<float,512> output{};std::array<float,256> input{};for(std::size_t i=0;i<input.size();++i)input[i]=static_cast<float>(i)/512;
    CHECK(engine.enqueue({ControlKind::play}));allocation_check::count=0;allocation_check::enabled=true;
    engine.process(input.data(),output.data(),128);allocation_check::enabled=false;CHECK(allocation_check::count==0);CHECK(engine.state().sample==500&&engine.state().count_remaining==65);CHECK(recorder->status().frames==0);
    CHECK(std::any_of(output.begin(),output.begin()+256,[](float value){return value!=0;}));
    allocation_check::enabled=true;engine.process(input.data(),output.data(),128);allocation_check::enabled=false;CHECK(allocation_check::count==0);
    CHECK(engine.state().count_remaining==0&&engine.state().sample==563);auto take=recorder->finish();CHECK(take.frames==63);auto raw=load_wav(take.path);CHECK(raw.samples.front()==input[65]&&raw.samples.back()==input[127]);
    TempFile prefix_file;auto prefix=std::make_shared<Recorder>(prefix_file.path,48000,400);graph.recordings={prefix};engine.prepare({48000,1,2,256},graph,{PlaybackState::paused,500,std::nullopt});CHECK(engine.enqueue({ControlKind::play}));
    allocation_check::count=0;allocation_check::enabled=true;engine.process(input.data(),output.data(),128);engine.process(input.data(),output.data(),128);allocation_check::enabled=false;CHECK(allocation_check::count==0);
    const auto early=prefix->finish();CHECK(early.frames==163&&early.status.fault==RecordFault::none);const auto prefix_wave=load_wav(early.path);CHECK(prefix_wave.samples.front()==input[93]&&prefix_wave.samples[35]==input[0]&&prefix_wave.samples[100]==input[65]);
    auto canceled=std::make_shared<Recorder>(cancel_file.path,48000,0);graph.recordings={canceled};engine.prepare({48000,1,2,256},graph);CHECK(engine.enqueue({ControlKind::play}));engine.process(input.data(),output.data(),64);CHECK(engine.enqueue({ControlKind::stop}));engine.process(input.data(),output.data(),128);CHECK(engine.state().count_remaining==0&&engine.state().sample==0&&engine.state().playback==PlaybackState::stopped);CHECK(canceled->finish().frames==0&&!std::filesystem::exists(cancel_file.path));
    RenderGraph loop;loop.click.playback=true;loop.click_time.tempos={{0,120}};engine.prepare({48000,0,2,256},loop,{PlaybackState::paused,0,LoopRange{0,128}});CHECK(engine.enqueue({ControlKind::play}));std::array<float,256> first{};engine.process(nullptr,first.data(),128);engine.process(nullptr,output.data(),128);CHECK(std::equal(first.begin(),first.end(),output.begin()));CHECK(engine.enqueue({ControlKind::click,0,20}));engine.process(nullptr,output.data(),128);CHECK(std::all_of(output.begin(),output.begin()+256,[](float value){return value==0;}));
}

void state_snapshot(){
    auto engine=std::make_shared<AudioEngine>();engine->prepare({48000,0,2,128},{},{PlaybackState::paused,100,LoopRange{100,200},90,7});
    RealtimeState head;CHECK(engine->try_state(head));CHECK(head.sample==100&&head.loop==LoopRange(100,200));
    EngineTransport transport(engine,Timeline(TimeMap{},48000));const auto previous=transport.state();
    {
        AudioEngineTestAccess::Busy busy(*engine);
        allocation_check::count=0;allocation_check::enabled=true;
        const bool read=engine->try_state(head);const auto held=transport.state();transport.poll();
        allocation_check::enabled=false;
        CHECK(!read&&head.sample==100&&head.play_start==90&&head.count_remaining==0&&head.loop==LoopRange(100,200));
        CHECK(held==previous&&allocation_check::count==0);
        rejects([&]{(void)engine->state();});
    }
    engine->prepare({48000,0,2,128},{},{PlaybackState::paused,300,std::nullopt});
    CHECK(engine->try_state(head));CHECK(head.sample==300&&!head.loop&&head.count_remaining==0);
    engine->prepare({48000,0,2,128},{});CHECK(engine->enqueue({ControlKind::play}));
    std::atomic<bool> done{};std::atomic<unsigned> bad{};unsigned successes{};
    std::jthread producer([&]{std::array<float,256> out{};for(unsigned i=0;i<50000;++i)engine->process(nullptr,out.data(),128);done=true;});
    while(!done){RealtimeState snapshot{PlaybackState::paused,123,LoopRange{12,34},56,78};if(engine->try_state(snapshot)){++successes;if(snapshot.sample%128||snapshot.play_start!=0||snapshot.loop||snapshot.count_remaining)++bad;}else if(snapshot.sample!=123||snapshot.loop!=LoopRange(12,34)||snapshot.play_start!=56||snapshot.count_remaining!=78||snapshot.playback!=PlaybackState::paused)++bad;}
    producer.join();CHECK(bad==0);CHECK(engine->try_state(head)&&head.sample==50000*128);CHECK(successes>0);
}
void momentary_restore(){
    using namespace mrs::processing;
    MidiPlayback player;MidiBuffer buffer;
    auto render=[&](Sample at,std::uint32_t frames){buffer.clear();allocation_check::count=0;allocation_check::frees=0;allocation_check::enabled=true;const auto ok=player.render(at,frames,true,buffer);allocation_check::enabled=false;CHECK(ok&&allocation_check::count==0&&allocation_check::frees==0);};
    auto count=[&](std::uint32_t at,MidiKind kind,std::uint8_t channel,std::uint8_t pitch,std::uint8_t velocity){return std::count(buffer.view().begin(),buffer.view().end(),MidiEvent{at,kind,channel,pitch,velocity});};
    // Same physical channel: adjacent and overlapping holds across rows.
    player.prepare({{0,8,24,80,0,false,NoteRole::latch,0,500},
                    {10,60,26,70,0,false,NoteRole::momentary,1,500},
                    {30,80,27,73,0,false,NoteRole::momentary,2,500},
                    {80,100,26,72,0,false,NoteRole::momentary,1,500},
                    {40,48,25,90,0,false,NoteRole::latch,0,500},
                    {0,8,23,63,1,false,NoteRole::latch,0,500},
                    {15,50,29,69,1,false,NoteRole::momentary,1,500},
                    {100,130,50,78,0}});
    render(0,120);
    CHECK(count(60,MidiKind::note_on,0,25,90)==0&&count(80,MidiKind::note_on,0,25,90)==0);
    CHECK(count(50,MidiKind::note_on,1,23,63)==1&&count(100,MidiKind::note_on,1,23,63)==0);
    const auto off=std::find(buffer.view().begin(),buffer.view().end(),MidiEvent{100,MidiKind::note_off,0,26,0});
    CHECK(off!=buffer.view().end()&&std::distance(off,buffer.view().end())>=3);
    CHECK((*(off+1)==MidiEvent{100,MidiKind::note_on,0,25,90}));
    CHECK((*(off+2)==MidiEvent{100,MidiKind::note_on,0,50,78}));
    CHECK(count(108,MidiKind::note_off,0,25,0)==1);
    render(55,1);CHECK(count(0,MidiKind::note_on,0,25,90)==1&&count(0,MidiKind::note_on,0,26,70)==1&&count(0,MidiKind::note_on,0,27,73)==1);
    render(100,1);CHECK(count(0,MidiKind::note_on,0,25,90)==1&&count(0,MidiKind::note_on,0,50,78)==1);
    render(110,1);CHECK(count(0,MidiKind::note_on,0,25,90)==1&&count(0,MidiKind::note_on,0,50,78)==1);
    player.prepare({{0,4,24,80,0,false,NoteRole::latch,0,100},
                    {0,4,25,81,0,false,NoteRole::latch,3,100},
                    {10,40,26,82,0,false,NoteRole::momentary,3,100},
                    {40,50,50,100,0}});
    render(0,60);CHECK(count(40,MidiKind::note_on,0,25,81)==1&&count(40,MidiKind::note_on,0,24,80)==0);
    // Slide In/Out uses a different Momentary key. It restores the actual
    // preceding latch, not specifically Sustain or Palm Mute.
    player.prepare({{0,4,25,81,0,false,NoteRole::latch,0,100},
                    {10,40,27,82,0,false,NoteRole::momentary,1,100},
                    {40,50,53,100,0}});
    render(0,60);CHECK(count(40,MidiKind::note_off,0,27,0)==1&&count(40,MidiKind::note_on,0,25,81)==1&&count(40,MidiKind::note_on,0,53,100)==1);
    // Explicit keyswitch channel: a later authored latch on a separate lane
    // supersedes the earlier channel default, even with no same-lane latch.
    player.prepare({{0,4,24,80,3,false,NoteRole::latch,0,100},
                    {5,9,25,81,3,false,NoteRole::latch,3,100},
                    {10,40,26,82,3,false,NoteRole::momentary,1,100},
                    {40,50,50,100,0}});
    render(0,60);CHECK(count(40,MidiKind::note_on,3,25,81)==1&&count(40,MidiKind::note_on,3,24,80)==0);
    player.prepare({{0,4,24,80,0,false,NoteRole::latch,0,40},
                    {10,40,26,82,0,false,NoteRole::momentary,0,40},
                    {10,40,29,83,1,false,NoteRole::momentary,0,40}});
    render(0,60);CHECK(count(40,MidiKind::note_on,0,24,80)==0&&count(40,MidiKind::note_on,1,24,80)==0);
    player.prepare({{0,4,24,80,0,false,NoteRole::latch,0,100},
                    {10,40,26,82,0,false,NoteRole::momentary,0,100},
                    {40,44,25,91,0,false,NoteRole::latch,0,100}});
    render(0,60);CHECK(count(40,MidiKind::note_on,0,25,91)==1&&count(40,MidiKind::note_on,0,24,80)==0);
    Project project;project.id=new_id();project.title="Articulation test";Track track;track.id=new_id();track.name="Test instrument";track.kind=TrackKind::instrument;
    track.articulations=ArticulationMap{"Test","sus",0,10,{{"sus","Sustain",0,24,80,-1,false},{"pm","Palm mute",0,26,90,-1,true}}};project.tracks={track};
    Clip clip;clip.id=new_id();clip.track=track.id;clip.name="Test";clip.midi=MidiClip{0,2*ppq,0,{{new_id(),0,ppq,50,90,0},{new_id(),ppq,ppq,51,91,0}}};
    clip.midi->articulations={{0,ppq,"pm",1,0}};clip.midi->articulation_lanes=2;project.clips={clip};project.validate();
    player.prepare(compile_midi_clips(project,std::array{track.id}).front());
    const auto boundary=Timeline(project.time,project.sample_rate).to_samples(ppq);
    render(0,static_cast<std::uint32_t>(boundary+1));CHECK(count(static_cast<std::uint32_t>(boundary),MidiKind::note_on,0,24,80)==1);
    // Start from bar 15 with a temporary switch on row 2 and a 10 ms lead.
    {
        auto song=project;
        song.tracks.front().articulations->lead_ms=10;
        auto& midi=*song.clips.front().midi;
        midi.start=56*ppq;
        midi.articulations.front().length=ppq/4;
        const Timeline time(song.time,song.sample_rate);
        const auto start=time.to_samples(midi.start);
        const auto duration=static_cast<std::uint32_t>(time.to_samples(midi.start+ppq/4)-start);
        for(const auto offset:{0u,1000u}){
            player.prepare(compile_midi_clips(song,std::array{track.id}).front());
            render(start-offset,duration+offset+1);
            CHECK(count(duration+offset,MidiKind::note_on,0,24,80)==1);
            CHECK(std::ranges::count_if(buffer.view(),[](const auto& e){return e.kind==MidiKind::note_on&&e.data1==24;})==1);
            CHECK(std::ranges::count_if(buffer.view(),[](const auto& e){return e.kind==MidiKind::note_on&&e.data1==26;})==1);
        }
    }
    // A default on lane zero must not mask a newer switch on the same channel.
    for(bool adapt:{false,true}){
        auto song=project;
        song.tracks.front().articulations->rows.push_back({"alt","Alternate",0,25,85,-1,false});
        auto& midi=*song.clips.front().midi;
        midi.articulations={{ppq/4,ppq/4,"alt",1,0},{ppq/2,ppq/2,"pm",0,0}};
        song.clips.front().smart_arranger_enabled=false;
        midi.riff_adapt_enabled=adapt;
        if(adapt){
            midi.source_chords={{0,2*ppq,"C",parse_chord_harmony("C")}};
            song.chords={{new_id(),"D",0,2*ppq}};
            midi.notes.front().tessitura_percent=100;
        }
        const auto saved=deserialize(serialize(song));
        CHECK(song==saved);
        player.prepare(compile_midi_clips(saved,std::array{track.id}).front());
        render(0,static_cast<std::uint32_t>(boundary+1));
        CHECK(song==saved);
        const auto at=static_cast<std::uint32_t>(boundary);
        CHECK(count(0,MidiKind::note_on,0,24,80)==1);
        CHECK(count(at/4,MidiKind::note_on,0,25,85)==1);
        CHECK(count(at/2,MidiKind::note_on,0,26,90)==1);
        CHECK(count(at,MidiKind::note_off,0,26,0)==1);
        CHECK(count(at,MidiKind::note_on,0,25,85)==1&&count(at,MidiKind::note_on,0,24,80)==0);
    }
}
void riff_preview(){
    momentary_restore();
    using namespace mrs::processing;
    {
        Project target;target.id=new_id();target.title="Harmonic groove";
        Track track;track.id=new_id();track.name="Bass";track.kind=TrackKind::instrument;
        target.tracks={track};target.chords={{new_id(),"D",0,2*ppq},{new_id(),"F",2*ppq,4*ppq}};
        Project preview=target;preview.chords.clear();Clip clip;clip.id=new_id();clip.track=track.id;clip.name="Source";
        clip.midi=MidiClip{0,ppq,0,{{new_id(),0,ppq/4,48,100,0},{new_id(),ppq/2,ppq/4,52,80,0}}};
        clip.midi->source_chords={{0,ppq,"C",parse_chord_harmony("C")}};
        preview.clips={clip};const auto saved=preview;
        const auto original=compile_midi_clips(preview,std::array{track.id}).front();
        const auto variants=prepare_harmonic_riff_preview(target,preview,track.id,ppq/2,0.,original,0);
        const auto at=[&](std::int64_t cycle)->const auto&{
            const auto next=std::upper_bound(variants.begin(),variants.end(),cycle,[](auto x,const auto& v){return x<v.first_cycle;});
            return next==variants.begin()?original:std::prev(next)->notes;
        };
        // Negative cycle crosses the project start; valid sounding onset
        // at zero is adapted. Cycle 1 crosses the D -> F chord boundary.
        CHECK(at(-1)[1].pitch%12==6&&at(0)[0].pitch%12==2&&at(0)[1].pitch%12==6);
        CHECK(at(1)[0].pitch%12==2&&at(1)[1].pitch%12==9);
        CHECK(at(2)[0].pitch%12==5&&at(2)[1].pitch%12==9);
        CHECK(at(4)==original&&preview==saved);
        const auto early=prepare_harmonic_riff_preview(target,preview,track.id,ppq/2,ppq/2,original,0);
        const auto pre=std::upper_bound(early.begin(),early.end(),1,[](auto x,const auto& v){return x<v.first_cycle;});
        CHECK(pre!=early.begin()&&std::prev(pre)->notes[0].pitch%12==5);
    }
    {
        Project target;target.id=new_id();target.title="Markerless chord-step groove";target.sample_rate=48000;
        Track track;track.id=new_id();track.name="Bass";track.kind=TrackKind::instrument;
        target.tracks={track};target.chords={{new_id(),"C",0,4*ppq},{new_id(),"Dm",4*ppq,4*ppq+ppq/2},{new_id(),"C",4*ppq+ppq/2,8*ppq}};
        Project preview=target;preview.chords.clear();Clip clip;clip.id=new_id();clip.track=track.id;clip.name="Markerless";
        clip.midi=MidiClip{0,ppq,0,{{new_id(),0,ppq,52,93,0}}};
        auto& note=clip.midi->notes.front();note.tessitura_percent=100;note.tessitura_chord_steps=true;
        preview.clips={clip};const auto saved=preview;
        const Timeline timeline(target.time,target.sample_rate);
        const auto anchor=riff_preview_sync_anchor(timeline,2*ppq,true,false,true);
        CHECK(anchor==4*ppq&&riff_preview_sync_anchor(timeline,4*ppq+3*ppq/4,false,true,true)==anchor);
        CHECK(riff_preview_sync_anchor(timeline,2*ppq,false,false,false)==2*ppq);
        const auto original=compile_midi_clips(preview,std::array{track.id}).front();
        const auto variants=prepare_harmonic_riff_preview(target,preview,track.id,anchor,0.,original,0);
        const auto at=[&](const std::vector<RiffPreviewVariation>& choices,std::int64_t cycle)->int{
            const auto next=std::upper_bound(choices.begin(),choices.end(),cycle,[](auto x,const auto& v){return x<v.first_cycle;});
            return next==choices.begin()?original.front().pitch:std::prev(next)->notes.front().pitch;
        };
        // At request time bar 1 has C; actual Sync launch bar 2 is Dm.
        // Subsequent loops must follow the actual chord, not latch the launch pitch.
        CHECK(at(variants,-1)==55&&at(variants,0)==53&&at(variants,1)==55&&preview==saved);
        auto positioned=clip;positioned.midi->start=anchor;auto dropped=positioned.midi->notes;
        apply_riff_tessitura(target,positioned,dropped,0.);
        CHECK(dropped.front().pitch==at(variants,0));
        auto octave=preview;octave.clips.front().midi->notes.front().tessitura_chord_steps=false;
        const auto octaves=prepare_harmonic_riff_preview(target,octave,track.id,anchor,0.,original,0);
        CHECK(at(octaves,0)==64&&at(octaves,1)==64);
        auto neutral=preview;neutral.clips.front().midi->notes.front().tessitura_percent=0;
        CHECK(prepare_harmonic_riff_preview(target,neutral,track.id,anchor,0.,original,0).empty());

        RiffPreview player;std::vector<MidiBuffer> midi(1);
        RiffPreviewOptions options{true,true,true};options.riff_adapt=true;
        options.sync_origin_quarter=double(anchor)/ppq;
        const auto rate=RiffPreview::sync_samples_per_quarter;
        const auto length=static_cast<Sample>(rate);
        CHECK(player.start(0,original,length,1,{},options,0,variants));
        const auto render=[&](const RiffPreviewClock& clock){
            midi.front().clear();allocation_check::count=0;allocation_check::frees=0;allocation_check::enabled=true;
            player.render(midi,16,1,clock,[](std::size_t,bool,bool){return true;},[](std::size_t,Sample,Sample){return false;},
                [](std::size_t,const MidiPlayback&,Sample,std::uint32_t,MidiBuffer&){return true;},[](std::size_t){CHECK(false);});
            allocation_check::enabled=false;CHECK(allocation_check::count==0&&allocation_check::frees==0);
        };
        // Actual scheduled launch occurs eight samples into this device block.
        render({true,true,4*length-8,4.-8./rate,1./rate,{4,4,0.,true},{}});
        CHECK(player.state().playing&&!player.state().waiting);
        CHECK(std::ranges::any_of(midi.front().view(),[](const auto& event){return event.kind==MidiKind::note_on&&event.data1==53&&event.offset==8;}));
        // Replace later in bar 2, after the target chord changed to C:
        // chase the note from its true bar-start onset (still F), not G.
        options.next_bar=false;options.replace=true;
        const auto replacement=riff_preview_sync_anchor(timeline,4*ppq+3*ppq/4,false,true,true);
        options.sync_origin_quarter=double(replacement)/ppq;
        CHECK(player.start(0,original,length,1,{},options,0,prepare_harmonic_riff_preview(target,preview,track.id,replacement,0.,original,0)));
        render({true,true,4*length+3*length/4,4.75,1./rate,{4,4,4.,true},{}});
        CHECK(player.state().playing&&!player.state().waiting);
        CHECK(std::ranges::any_of(midi.front().view(),[](const auto& event){return event.kind==MidiKind::note_on&&event.data1==53&&event.offset==0;}));
        CHECK(!std::ranges::any_of(midi.front().view(),[](const auto& event){return event.kind==MidiKind::note_on&&event.data1==55;}));
    }
    {
        // Observe the state at the precise handoff boundary, where the UI
        // timer can poll after the mailbox has been consumed but before the
        // replacement plan has been installed. No transient Stop is valid.
        RiffPreview preview;std::vector<MidiBuffer> midi(1);
        const auto conflict=[](std::size_t,Sample,Sample){return false;};
        const auto restore=[](std::size_t,const MidiPlayback&,Sample,std::uint32_t,MidiBuffer&){return true;};
        const auto fault=[](std::size_t){CHECK(false);};
        const RiffPreviewClock clock{true,true,0,0.,1./RiffPreview::sync_samples_per_quarter,{4,4,0.,true},{}};
        auto play=RiffPreviewOptions{true,true,false};
        CHECK(preview.start(0,{{0,1000,60,127,0}},1000,1,{},play));
        preview.render(midi,128,1,clock,[&](std::size_t,bool,bool){CHECK(preview.state().playing);return true;},conflict,restore,fault);
        midi.front().clear();play.replace=true;
        CHECK(preview.start(0,{{0,800,62,127,0}},800,1,{},play));
        auto nextClock=clock;nextClock.position=128;nextClock.quarter=128./RiffPreview::sync_samples_per_quarter;
        preview.render(midi,128,1,nextClock,[&](std::size_t,bool,bool){CHECK(preview.state().playing);return true;},conflict,restore,fault);
        CHECK(preview.state().playing&&!preview.state().waiting&&std::abs(preview.state().progress-.32)<1e-8);
        const auto events=midi.front().view();
        CHECK(events.size()==2&&events[0].kind==MidiKind::note_off&&events[0].data1==60&&events[1].kind==MidiKind::note_on&&events[1].data1==62);
    }
    struct GrooveSynth final:IProcessor{
        std::array<float,2048> held{};
        float expression=1.f;bool raisedBend{};
        std::vector<ParameterInfo> parameters()const override{return {};}
        void prepare(ProcessConfig)override{}void restore(const PluginState&)override{}PluginState capture()const override{return {};}
        bool set_parameter(std::uint32_t,float)noexcept override{return false;}std::optional<float> parameter_value(std::uint32_t)const noexcept override{return {};}
        std::uint32_t latency()const noexcept override{return 0;}bool live_safe()const noexcept override{return true;}void warm()override{}void reset()noexcept override{held.fill(0);expression=1.f;raisedBend=false;}
        void process(ProcessBlock b)noexcept override{for(std::uint32_t f=0;f<b.frames;++f){for(const auto& e:b.midi)if(e.offset==f){auto& n=held[e.channel*128+e.data1];if(e.kind==MidiKind::note_on)n=e.data2/127.f*.25f;else if(e.kind==MidiKind::note_off)n=0;else if(e.kind==MidiKind::cc&&e.data1==11)expression=e.data2/127.f;else if(e.kind==MidiKind::pitch_bend)raisedBend=e.data2>64;}float sum=0;for(const auto n:held)sum+=n;for(std::uint32_t c=0;c<b.channels;++c)b.audio[f*b.channels+c]=sum*expression*(raisedBend?2.f:1.f);}}
    };
    const auto synth=[](){GraphState graph;graph.id=new_id();NodeState node;node.id=new_id();node.processor_id="groove-synth";graph.nodes={node};graph.outputs={node.id};return std::make_shared<PreparedGraph>(GraphSnapshot{std::make_shared<const GraphState>(graph),0,false,false},ProcessConfig{48000,2,128,128,true},[](const NodeState&){return std::make_unique<GrooveSynth>();});};
    for(auto workers:{1U,4U}){
        auto engine=std::make_shared<AudioEngine>();RenderGraph graph;graph.mixer.resize(2);graph.inserts={synth(),synth()};graph.live_midi={true,true};engine->prepare({48000,0,2,128,17,workers},graph);std::array<float,256> out{};
        const auto pump=[&]{allocation_check::count=0;allocation_check::frees=0;allocation_check::enabled=true;engine->process(nullptr,out.data(),128);allocation_check::enabled=false;CHECK(allocation_check::count==0&&allocation_check::frees==0);};
        CHECK(engine->start_riff_preview(0,{{21,77,60,127,0}},100));pump();for(int frame=0;frame<128;++frame)CHECK(out[static_cast<std::size_t>(frame)*2]==(frame>=21&&frame<77?.25f:0.f));pump();CHECK(!engine->riff_preview_playing());
        // The real preview mailbox uses the same scheduler, on both worker counts.
        // This synthetic processor counts each held MIDI key, including switches.
        CHECK(engine->start_riff_preview(0,{{0,8,24,127,0,false,NoteRole::latch,0,100},{16,48,26,127,0,false,NoteRole::momentary,1,100},{48,64,50,127,0}},100));
        pump();for(int frame=0;frame<128;++frame){
            const auto expected=(frame<8||(frame>=16&&frame<48)||(frame>=56&&frame<64))?.25f:frame>=48&&frame<56?.50f:0.f;
            CHECK(out[static_cast<std::size_t>(frame)*2]==expected);
        }
        pump();CHECK(!engine->riff_preview_playing());
        // Automation is delivered by the exact preview scheduler (including
        // worker partitioning), never a second VST or project-automation pipe.
        std::vector<PlaybackMidiEvent> automation{
            {0,{0,MidiKind::cc,0,11,64}},
            {19,{0,MidiKind::pitch_bend,0,0,80}},
            {52,{0,MidiKind::cc,0,11,32}}};
        CHECK(engine->start_riff_preview(0,{{0,1000,60,127,0}},1000,std::move(automation)));
        pump();for(int frame=0;frame<128;++frame){
            auto expected=.25f*((frame<52?64.f:32.f)/127.f)*(frame<19?1.f:2.f);
            CHECK(std::abs(out[static_cast<std::size_t>(frame)*2]-expected)<1e-6f);
        }
        // Preview stop resets its temporary controller values to the same
        // scheduler defaults; subsequent note-only preview starts neutral.
        engine->stop_riff_preview();pump();CHECK(out.back()==0&&!engine->riff_preview_playing());
        CHECK(engine->start_riff_preview(0,{{0,1000,60,127,0}},1000));pump();CHECK(out.back()==.25f);engine->stop_riff_preview();pump();CHECK(out.back()==0&&!engine->riff_preview_playing());
        CHECK(engine->start_riff_preview(0,{{0,1000,60,127,0}},1000));pump();CHECK(out.back()==.25f);CHECK(engine->start_riff_preview(1,{{0,1000,61,127,0}},1000));pump();CHECK(out.back()==.25f);CHECK(engine->enqueue({ControlKind::play}));pump();CHECK(out.back()==0&&!engine->riff_preview_playing());
        // Standalone loop keeps the exact length and restarts within a chunk.
        CHECK(engine->enqueue({ControlKind::stop}));pump();
        CHECK(engine->start_riff_preview(0,{{0,25,60,127,0}},40,{},RiffPreviewOptions{true,false}));pump();
        for(int frame=0;frame<128;++frame)CHECK(out[static_cast<std::size_t>(frame)*2]==(frame%40<25?.25f:0.f));
        const auto standalone=engine->riff_preview_state();CHECK(standalone.playing&&!standalone.waiting&&std::abs(standalone.progress-.2)<1e-8);
        pump();for(int frame=0;frame<128;++frame)CHECK(out[static_cast<std::size_t>(frame)*2]==((128+frame)%40<25?.25f:0.f));
        engine->stop_riff_preview();pump();CHECK(!engine->riff_preview_playing()&&out.back()==0.f);

        // The second instrument is real timeline accompaniment. The riff is
        // projected from the musical reference, including an in-block tempo
        // change, and repeats at the corresponding musical boundary.
        graph.midi_notes={ {},{{0,10000,67,127,0}} };
        graph.tempos={{0,120,0.},{80,240,80./RiffPreview::sync_samples_per_quarter}};
        engine->prepare({48000,0,2,128,17,workers},graph);
        // The application publishes the request before Play. If a device
        // callback arrives first, both clocks stay still until joint launch.
        engine->reset_live_router(true);
        CHECK(engine->start_riff_preview(0,{{0,32,60,127,0}},64,{},RiffPreviewOptions{true,true,false}));pump();
        CHECK(engine->riff_preview_state().waiting&&engine->state().sample==0&&out.back()==0.f);
        CHECK(engine->enqueue({ControlKind::play}));pump();
        for(int frame=0;frame<128;++frame){const auto has_riff=frame<32||(frame>=64&&frame<88)||(frame>=104&&frame<120);CHECK(out[static_cast<std::size_t>(frame)*2]==(has_riff?.50f:.25f));}
        const auto sync=engine->riff_preview_state();CHECK(sync.playing&&!sync.waiting&&std::abs(sync.progress-.75)<1e-8);
        engine->stop_riff_preview();pump();CHECK(!engine->riff_preview_playing()&&engine->state().playback==PlaybackState::playing);
        for(float sample:out)CHECK(sample==.25f);
        // Explicit seek cancels preview, including its MIDI/CC state, but
        // permits timeline accompaniment to continue at the new head.
        CHECK(engine->start_riff_preview(0,{{0,1000,60,127,0}},1000,{},RiffPreviewOptions{true,true,false}));pump();CHECK(out.back()==.50f);
        CHECK(engine->enqueue({ControlKind::seek,500}));pump();CHECK(!engine->riff_preview_playing()&&out.back()==.25f);

        // Join an already playing 1/64 project: the next bar is exactly sample
        // 1500 at 120 BPM. The waiting playhead has no synthetic clock motion.
        graph.tempos={{0,120,0.}};graph.click_time.meters={{1,1,64}};graph.meters.clear();
        engine->prepare({48000,0,2,128,17,workers},graph);
        CHECK(engine->enqueue({ControlKind::seek,1300}));CHECK(engine->enqueue({ControlKind::play}));pump();
        CHECK(engine->start_riff_preview(0,{{0,32,60,127,0}},64,{},RiffPreviewOptions{false,true,true}));
        // Callback starts at 1428, so the first attack is at offset 72.
        pump();for(int frame=0;frame<128;++frame)CHECK(out[static_cast<std::size_t>(frame)*2]==(frame>=72&&frame<104?.50f:.25f));
        const auto joining=engine->riff_preview_state();CHECK(joining.playing&&!joining.waiting&&std::abs(joining.progress-.875)<1e-8);
        pump();CHECK(!engine->riff_preview_playing());

        // A live switch starts at the musical phase of the current bar;
        // it must not wait for a new bar or stop/restart the accompaniment.
        // On this meter, the current bar starts at sample 1500.
        CHECK(engine->start_riff_preview(0,{{0,1000,60,127,0}},1000,{},RiffPreviewOptions{true,true,false,false,true}));
        const auto switchHead=engine->state().sample;
        pump();CHECK(engine->state().playback==PlaybackState::playing);
        CHECK(!engine->riff_preview_state().waiting&&engine->riff_preview_playing());
        const auto expectedPhase=std::fmod(static_cast<double>(switchHead+128-1500),1000.)/1000.;
        CHECK(std::abs(engine->riff_preview_state().progress-expectedPhase)<1e-8);
        engine->stop_riff_preview();pump();

        // Prepared harmonic variations are selected by actual musical cycle.
        // Changing schedule at a loop edge must release the old adapted key
        // without touching the continuing accompaniment or allocating in RT.
        graph.click_time.meters={{1,4,4}};graph.meters.clear();graph.inserts={synth(),synth()};
        engine->prepare({48000,0,2,128,17,workers},graph);
        RiffPreviewOptions harmonic{true,true,false,true,false,0.};
        CHECK(engine->start_riff_preview(0,{{0,64,60,127,0}},64,{},harmonic,
            {{1,{{0,64,62,64,0}}},{2,{{0,64,64,32,0}}}}));
        CHECK(engine->enqueue({ControlKind::play}));pump();
        for(int frame=0;frame<128;++frame)
            CHECK(std::abs(out[static_cast<std::size_t>(frame)*2]-(frame<64?.5f:.25f+.25f*64.f/127.f))<1e-6f);
        pump();CHECK(std::abs(out.back()-(.25f+.25f*32.f/127.f))<1e-6f);
        CHECK(engine->enqueue({ControlKind::stop}));pump();CHECK(out.back()==0.f);

        // A genuinely empty instrument with a default articulation map,
        // and a muted populated MIDI clip, compile to empty lanes. Verify
        // live transport sync with the real compiler, CC, bend and latch.
        graph.click_time.meters={{1,1,64}};graph.meters.clear();
        Project previewProject;previewProject.id=new_id();previewProject.title="Sync gap";previewProject.sample_rate=48000;
        Track previewTrack;previewTrack.id=new_id();previewTrack.name="Bass";previewTrack.kind=TrackKind::instrument;
        ArticulationMap map;map.name="Test map";map.default_id="sustain";map.rows={{"sustain","Sustain"}};
        previewTrack.articulations=map;previewProject.tracks={previewTrack};
        const std::array<Id,1> ids{previewTrack.id};
        const auto emptyNotes=compile_midi_clips(previewProject,ids);const auto emptyControls=compile_midi_events(previewProject,ids);
        CHECK(emptyNotes[0].empty()&&emptyControls[0].empty());
        Clip muted;muted.id=new_id();muted.track=previewTrack.id;muted.name="Muted";muted.muted=true;muted.midi=MidiClip{};
        muted.midi->notes={{new_id(),0,ppq,60,100,0}};
        muted.midi->events={{new_id(),0,static_cast<int>(MidiKind::cc),0,11,45}};
        muted.midi->articulations={{0,ppq,"sustain"}};
        previewProject.clips={muted};
        const auto mutedNotes=compile_midi_clips(previewProject,ids);const auto mutedControls=compile_midi_events(previewProject,ids);
        CHECK(mutedNotes[0].empty()&&mutedControls[0].empty());
        for(const auto& lane:std::array{emptyNotes[0],mutedNotes[0]}){
            graph.midi_notes[0]=lane;graph.midi_events.resize(2);graph.midi_events[0].clear();
            engine->prepare({48000,0,2,128,17,workers},graph);
            CHECK(engine->enqueue({ControlKind::seek,1300}));CHECK(engine->enqueue({ControlKind::play}));pump();
            CHECK(engine->riff_preview_sync_available(0,true));
            CHECK(engine->start_riff_preview(0,{{0,8,24,127,0,false,NoteRole::latch,0,200},{8,200,60,127,0}},200,
                {{0,{0,MidiKind::cc,0,11,64}},{8,{0,MidiKind::pitch_bend,0,0,80}}},RiffPreviewOptions{true,true,true}));
            pump();CHECK(engine->riff_preview_playing());
            CHECK(std::abs(out.back()-(.25f+.25f*64.f/127.f*2.f))<1e-6f);
            // Replace an actually sounding stateful riff (different length,
            // pitch, latch and controls) on the same instrument route.
            CHECK(engine->start_riff_preview(0,{{0,8,25,127,0,false,NoteRole::latch,0,350},{8,350,62,127,0}},350,
                {{0,{0,MidiKind::cc,0,11,100}},{8,{0,MidiKind::pitch_bend,0,0,64}}},RiffPreviewOptions{true,true,false,false,true}));
            pump();CHECK(engine->riff_preview_playing()&&!engine->riff_preview_state().waiting&&engine->state().playback==PlaybackState::playing);
            CHECK(std::abs(out.back()-(.25f+.25f*100.f/127.f))<1e-6f);
            engine->stop_riff_preview();pump();CHECK(!engine->riff_preview_playing()&&engine->state().playback==PlaybackState::playing);
            CHECK(out.back()==.25f);
        }
        // Earlier and later events are not grounds for blocking an actual
        // vacant interval. Stop before a newly conflicting chunk and preserve
        // the expression left by the authored earlier point.
        graph.midi_notes[0]={{400,700,61,127,0}};
        graph.midi_events[0]={{0,{0,MidiKind::cc,0,11,100}},{600,{0,MidiKind::cc,0,11,90}}};
        engine->prepare({48000,0,2,128,17,workers},graph);
        CHECK(engine->enqueue({ControlKind::play}));pump();
        CHECK(engine->riff_preview_sync_available(0,true));
        CHECK(engine->start_riff_preview(0,{{0,1000,60,127,0}},1000,{{0,{0,MidiKind::cc,0,11,64}}},RiffPreviewOptions{true,true,false}));
        pump();CHECK(engine->riff_preview_playing());CHECK(std::abs(out.back()-(.25f+.25f*64.f/127.f))<1e-6f);
        pump();CHECK(engine->riff_preview_playing());
        pump();CHECK(!engine->riff_preview_playing());
        CHECK(std::abs(out.back()-(.25f+.25f*100.f/127.f))<1e-6f);
        // Conflicting event at the starting head rejects only the preview;
        // it must not send preview resets that corrupt timeline controllers.
        CHECK(engine->start_riff_preview(0,{{0,200,24,90,0,false,NoteRole::latch,0,200}},200,{},RiffPreviewOptions{true,true,false}));
        pump();CHECK(!engine->riff_preview_playing());CHECK(std::abs(out.back()-(.25f+.25f*90.f/127.f))<1e-6f);
        // A one-shot that completes inside its first device chunk is still
        // the owner at offset 0; a future control lane must not chase its
        // default over the preview expression. Later MIDI is untouched.
        graph.midi_notes[0]={{96,180,61,127,0}};
        graph.midi_events[0]={{96,{0,MidiKind::cc,0,11,100}}};
        // Independent graph fixture: the previous synth still holds the
        // arranged note from the preceding conflict case.
        graph.inserts={synth(),synth()};
        engine->prepare({48000,0,2,128,17,workers},graph);
        CHECK(engine->start_riff_preview(0,{{0,20,60,127,0}},32,{{0,{0,MidiKind::cc,0,11,64}}},RiffPreviewOptions{false,true,false}));
        CHECK(engine->enqueue({ControlKind::play}));pump();CHECK(!engine->riff_preview_playing());
        CHECK(std::abs(out.front()-(.25f+.25f*64.f/127.f))<1e-6f);
        CHECK(std::abs(out.back()-(.25f+.25f*100.f/127.f))<1e-6f);
        // An interpolation in the window conflicts, unlike points elsewhere.
        MidiPlayback scheduler;scheduler.prepare({},{{100,{0,MidiKind::cc,0,11,64},1,200,64,100,0}});
        CHECK(!scheduler.preview_conflict(0,100));CHECK(scheduler.preview_conflict(101,150));CHECK(!scheduler.preview_conflict(201,250));
        graph.midi_events[0].clear();
        // A transport loop wrap begins a fresh preview phrase and does not
        // carry the previous loop's note/CC state into its next pass.
        graph.midi_notes[0].clear();graph.click_time.meters={{1,4,4}};graph.inserts={synth(),synth()};
        engine->prepare({48000,0,2,128,17,workers},graph);
        CHECK(engine->enqueue({ControlKind::loop,0,70}));CHECK(engine->enqueue({ControlKind::play}));
        CHECK(engine->start_riff_preview(0,{{0,25,60,127,0}},40,{},RiffPreviewOptions{true,true,false}));pump();
        for(int frame=0;frame<128;++frame)CHECK(out[static_cast<std::size_t>(frame)*2]==((frame%70)%40<25?.50f:.25f));
        CHECK(engine->riff_preview_playing());CHECK(engine->enqueue({ControlKind::stop}));pump();CHECK(!engine->riff_preview_playing()&&out.back()==0.f);

    }
}
int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::invalid_argument("expected suite");
        const std::string suite = argv[1];
        if(suite=="state_snapshot"){state_snapshot();std::cout<<"PASS state_snapshot: "<<assertions<<" checks\n";return 0;}
        if(suite=="riff_preview")riff_preview();else if(suite=="performance")performance();else if(suite=="metronome")metronome();else if(suite=="callback_blocks")callback_blocks();else if (suite=="pdc") pdc(); else if (suite=="inserts") inserts(); else if(suite=="insert_switch")insert_switch(); else if (suite=="multi_input") multi_input(); else if (suite=="stop_anchor") stop_anchor(); else if (suite=="hardware") hardware(); else if (suite=="master_export") { master_export(); offline_range(); offline_loaded_instrument(); offline_stems(); offline_streaming(); } else if (suite=="sends") sends(); else if (suite=="buses") buses(); else if (suite=="mixer") mixer(); else if (suite=="render") render(); else if (suite=="transport") transport();
        else if (suite=="queue") queue(); else if (suite=="wav") wav();
        else if (suite=="device") device(); else if (suite=="metrics") metrics();
        else if (suite=="streaming") streaming(); else if (suite=="recording") recording();
        else if (suite=="independence") independence(); else throw std::invalid_argument("unknown suite");
        std::cout << "PASS " << suite << ": " << assertions << " checks\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
