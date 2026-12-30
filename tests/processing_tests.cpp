#include <mrs/processing.hpp>
#include <mrs/mr_strip.hpp>
#include <mrs/strip_spectrum.hpp>
#include "latency_fixture.hpp"
#include <mrs/audio.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cmath>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>

namespace {
std::atomic<bool> probing{};
std::atomic<std::size_t> allocations{};
#if defined(__GNUC__)
__attribute__((noinline))
#endif
void release_test_memory(void* ptr) noexcept { std::free(ptr); }
}
void* operator new(std::size_t n) {
    if (probing) ++allocations;
    if (auto* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { release_test_memory(p); }
void operator delete[](void* p) noexcept { release_test_memory(p); }
void operator delete(void* p, std::size_t) noexcept { release_test_memory(p); }
void operator delete[](void* p, std::size_t) noexcept { release_test_memory(p); }
namespace {
using namespace mrs::processing;
void check(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)), #__VA_ARGS__)
template<class F> void rejects(F f) {
    bool thrown = false; try { f(); } catch (const std::exception&) { thrown = true; } CHECK(thrown);
}
GraphSnapshot snapshot(GraphState state = demo_graph()) {
    state.validate();
    return {std::make_shared<const GraphState>(std::move(state)),0,false,false};
}
void midi() {
    MockMidiDevice device;
    CHECK(device.ports()[0].input && device.ports()[0].output);
    rejects([&] { device.open({"absent"}); });
    device.open({"mock-midi"});
    device.inject({3,MidiKind::note_on,2,60,0});
    MidiEvent event; CHECK(device.receive(event)); CHECK(!device.receive(event));
    auto g = demo_graph(); g.midi_routes[0].input_channel = 2; g.midi_routes[0].output_channel = 7; g.midi_routes[0].transpose = 12;
    PreparedGraph runtime{snapshot(g),{48000,2,128}};
    CHECK(runtime.enqueue_midi({"mock-midi"},event));
    std::array<float,256> audio{}; runtime.process(audio.data(),128);
    MidiOutput out; CHECK(runtime.pop_midi_output(out));
    CHECK(out.event.kind == MidiKind::note_off && out.event.channel == 7 && out.event.data1 == 72 && out.event.offset == 3);
    device.send(out.event); CHECK(device.sent().size() == 1);
    event.channel = 3; CHECK(runtime.enqueue_midi({"mock-midi"},event));
    runtime.process(audio.data(),128); CHECK(!runtime.pop_midi_output(out));
    event.channel = 2; event.data1 = 127;
    runtime.enqueue_midi({"mock-midi"},event);
    runtime.process(audio.data(),128); CHECK(!runtime.pop_midi_output(out));
    rejects([] { MidiEvent{0,MidiKind::cc,16,0,0}.validate(); });
    device.close(); CHECK(!device.connected());
    rejects([&] { device.send(event); });
    MidiBuffer full;
    for (std::size_t i = 0; i < event_capacity; ++i) CHECK(full.push({}));
    CHECK(!full.push({}));
}
void model() {
    const auto invalid = [](auto edit) { auto g = demo_graph(); edit(g); rejects([&] { g.validate(); }); };
    invalid([](auto& g) { g.nodes[0].id = g.id; });
    invalid([](auto& g) { g.nodes.push_back(g.nodes[0]); });
    invalid([](auto& g) { g.edges[0].to = {"absent"}; });
    invalid([](auto& g) { g.edges[0].from = g.nodes[0].id; });
    invalid([](auto& g) { g.edges.push_back(g.edges[0]); });
    invalid([](auto& g) { g.outputs.push_back(g.outputs[0]); });
    invalid([](auto& g) { g.midi_routes[0].input_channel = 16; });
    invalid([](auto& g) { g.nodes[0].parameters.push_back({0,1}); });
    invalid([](auto& g) { g.nodes[0].parameters[0].value = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](auto& g) { g.nodes[0].format = ProcessorFormat::vst3; g.nodes[0].plugin.class_id = "invalid"; });
    auto unsupported = demo_graph(); unsupported.nodes[0].processor_id = "missing";
    rejects([&] { PreparedGraph graph{snapshot(unsupported),{}}; });
    rejects([] { PreparedGraph graph{snapshot(),{0,2,128}}; });
    rejects([] { PreparedGraph graph{snapshot(),{48000,0,128}}; });
    auto large = demo_graph();
    for (int i = 1; i < 32; ++i) { auto n = large.nodes[0]; n.id = {"node"+std::to_string(i)}; large.nodes.push_back(n); }
    rejects([&] { PreparedGraph graph{snapshot(large),{48000,64,65536}}; });
}
GraphState two_nodes() {
    auto g = demo_graph(); auto n = g.nodes[0]; n.id = {"second"}; n.parameters = {{0,2}};
    g.nodes.push_back(n); g.edges.push_back({g.nodes[0].id,n.id,1}); g.outputs = {n.id}; return g;
}
void graph() {
    auto g = two_nodes(); PreparedGraph runtime{snapshot(g),{48000,2,8}};
    std::array<float,16> audio; audio.fill(0.4F); runtime.process(audio.data(),8);
    for (auto value : audio) CHECK(value == 0.4F); // serial 0.5 * 2
    g.edges.push_back({std::nullopt,g.nodes[1].id,0.5F});
    PreparedGraph mixed{snapshot(g),{48000,2,8}};
    audio.fill(0.4F); mixed.process(audio.data(),8);
    for (auto value : audio) CHECK(value == 0.8F); // sum then second gain
    g.nodes[1].bypass = true;
    PreparedGraph bypass{snapshot(g),{48000,2,8}};
    audio.fill(0.4F); bypass.process(audio.data(),8);
    for (auto value : audio) CHECK(value == 0.4F);
    GraphState empty; empty.id = {"empty"};
    PreparedGraph transparent{snapshot(empty),{48000,2,8}};
    audio.fill(0.3F); transparent.process(audio.data(),8); CHECK(audio[0] == 0.3F);
    auto cycle = two_nodes(); cycle.edges.push_back({cycle.nodes[1].id,cycle.nodes[0].id,1});
    rejects([&] { cycle.validate(); });
}
void parameters() {
    PreparedGraph runtime{snapshot(),{48000,2,8}};
    CHECK(runtime.enqueue_parameter({"gain"},{4,0,2}));
    CHECK(runtime.enqueue_parameter({"gain"},{2,0,1}));
    CHECK(runtime.enqueue_parameter({"gain"},{4,0,3})); // same offset: final enqueue wins
    std::array<float,16> audio; audio.fill(0.2F); runtime.process(audio.data(),8);
    CHECK(audio[0] == 0.1F && audio[4] == 0.2F);
    CHECK(std::abs(audio[8]-0.6F) < 0.00001F);
    rejects([&] { runtime.enqueue_parameter({"gain"},{0,99,1}); });
    rejects([&] { runtime.enqueue_parameter({"gain"},{0,0,5}); });
    rejects([&] { runtime.enqueue_parameter({"absent"},{0,0,1}); });
    CHECK(runtime.capture().nodes[0].parameters[0].value == 3);
}
void state() {
    auto shared = std::make_shared<GraphStore>(demo_graph());
    const auto arrange = shared, live = shared;
    int a = 0, l = 0;
    auto ac = arrange->subscribe([&](const auto&) { ++a; });
    auto lc = live->subscribe([&](const auto&) { ++l; });
    const auto original = shared->state().graph;
    auto patch = *original; patch.patch_name = "Lead"; patch.nodes[0].parameters[0].value = 2;
    shared->replace(patch); CHECK(a == 1 && l == 1 && live->state().graph->patch_name == "Lead");
    CHECK(original->patch_name == "Clean"); CHECK(shared->undo() && live->state().graph == original);
    CHECK(shared->redo() && arrange->state().graph->patch_name == "Lead");
    PreparedGraph runtime{shared->state(),{48000,2,8}};
    CHECK(runtime.enqueue_parameter({"gain"},{0,0,3}));
    std::array<float,16> audio; audio.fill(0.1F); runtime.process(audio.data(),8);
    auto captured = runtime.capture();
    PreparedGraph restored{snapshot(captured),{48000,2,8}};
    audio.fill(0.1F); restored.process(audio.data(),8);
    CHECK(std::abs(audio[0]-0.3F) < 0.00001F);
    const auto revision = shared->state().revision;
    patch.nodes[0].id = patch.id;
    rejects([&] { shared->replace(patch); }); CHECK(shared->state().revision == revision);
    shared->replace(*shared->state().graph); CHECK(shared->state().revision == revision);
    lc.disconnect();
    shared->undo(); CHECK(l == 3);
}
class MockProcessor final : public IProcessor {
    std::uint32_t latency_;
    PluginState saved_;
public:
    bool prepared{}, warmed{};
    explicit MockProcessor(std::uint32_t latency) : latency_(latency) {}
    std::vector<ParameterInfo> parameters() const override { return {}; }
    void prepare(ProcessConfig) override { prepared = true; }
    void restore(const PluginState& saved) override { CHECK(prepared); saved_ = saved; }
    PluginState capture() const override { return saved_; }
    bool set_parameter(std::uint32_t,float) noexcept override { return false; }
    std::optional<float> parameter_value(std::uint32_t) const noexcept override { return {}; }
    std::uint32_t latency() const noexcept override { return latency_; }
    bool live_safe() const noexcept override { return true; }
    void warm() override { CHECK(prepared); warmed = true; }
    void reset() noexcept override {}
    void process(ProcessBlock block) noexcept override {
        for (auto e : block.midi) (void)block.midi_output.push(e);
    }
};
void latency() {
    {
        auto project=mrs::demo_project();
        mrs::NativeInsert fx;fx.id=mrs::new_id();fx.gain=0.5f;
        // Six directed transitions, including switching directly between bypass modes.
        for(const auto& [ctrl,mode]:std::array<std::pair<bool,int>,6>{{
                {false,2},{true,1},{true,0},{true,1},{false,2},{false,0}}}){
            fx.toggle_bypass(ctrl);
            CHECK(fx.bypass==(mode!=0)&&fx.full_bypass==(mode==2));
            project.master_inserts={fx};
            const auto bytes=mrs::serialize(project);
            CHECK(bytes.starts_with("MRS_CORE_SNAPSHOT 45\n")== (mode==2));
            CHECK(mrs::deserialize(bytes)==project);
        }
    }
    {
        auto state=two_nodes();
        for(auto& n:state.nodes){n.parameters.clear();n.processor_id="latency-fixture";}
        int instances{};
        PreparedGraph graph{snapshot(state),{48000,2,64,4096},[&](const auto& n){
            ++instances;return std::make_unique<LatencyFixture>(n.id==mrs::Id{"gain"}?2880:480);
        }};
        const std::array<mrs::Id,2> ids{state.nodes[0].id,state.nodes[1].id};
        std::array<mrs::NativeInsert,2> slots{};
        slots[0].id=ids[0];slots[1].id=ids[1];
        const auto impulse=[&](unsigned delay){
            CHECK(graph.latency().output==delay&&graph.node_latency(ids[1])==480&&instances==2);
            graph.panic();
            std::array<float,128> block{};
            const auto previous=allocations.load();
            for(unsigned offset=0;offset<3520;offset+=64){
                block.fill(0);if(!offset)block[0]=1.f;
                probing=true;graph.process(block.data(),64);probing=false;
                for(unsigned f=0;f<64;++f)CHECK(block[2*f]==(offset+f==delay?1.f:0.f));
            }
            CHECK(allocations.load()==previous);
        };
        impulse(3360);
        state.nodes[0].bypass=true;
        CHECK(graph.enqueue_parameters(state));impulse(3360);
        state.nodes[0].bypass=false;
        CHECK(graph.enqueue_parameters(state)); // still queued on entry to full bypass
        slots[0].toggle_bypass(false);
        graph.reorder_serial(ids,slots);impulse(480);
        CHECK(graph.capture().nodes[0].full_bypass);
        rejects([&]{graph.enqueue_parameters(state);});
        slots[0].toggle_bypass(true);
        graph.reorder_serial(ids,slots);impulse(3360);
        CHECK(graph.enqueue_parameters(state));impulse(3360);
    }
    {auto state=two_nodes();for(auto& node:state.nodes){node.parameters.clear();node.processor_id="latency-fixture";}
        int instances{};PreparedGraph graph{snapshot(state),{48000,2,17,128},[&](const auto& node){++instances;return std::make_unique<LatencyFixture>(node.id==mrs::Id{"gain"}?7:11);}};
        const std::array<mrs::Id,2> reverse{{{"second"},{"gain"}}},original{{{"gain"},{"second"}}},invalid{{{"gain"},{"gain"}}};
        for(const auto& order:{reverse,original,reverse}){graph.reorder_serial(order);CHECK(instances==2&&graph.latency().output==18);graph.panic();
            std::array<float,34> audio{};std::uint32_t position{};const auto count=allocations.load();
            while(position<40){audio.fill(0);const auto frames=std::min(17u,40-position);if(!position){audio[0]=.25f;audio[1]=-.5f;}probing=true;graph.process(audio.data(),frames);probing=false;
                for(std::uint32_t f=0;f<frames;++f){CHECK(audio[f*2]==(position+f==18?.25f:0.f));CHECK(audio[f*2+1]==(position+f==18?-.5f:0.f));}position+=frames;}CHECK(allocations.load()==count);}
        const auto before=graph.snapshot().graph;rejects([&]{graph.reorder_serial(invalid);});CHECK(graph.snapshot().graph==before&&instances==2);
    }

    auto wire=two_nodes();for(auto& n:wire.nodes){n.parameters.clear();n.processor_id="fixture";}wire.edges[1].from.reset();wire.outputs={wire.nodes[0].id,wire.nodes[1].id};
    const auto factory=[](const NodeState& n){return std::make_unique<LatencyFixture>(n.id==mrs::Id{"gain"}?7U:n.id==mrs::Id{"sum"}?0U:31U);};
    for(bool merge:{false,true}){
        auto state=wire;if(merge){auto sum=state.nodes[0];sum.id={"sum"};state.nodes.push_back(sum);state.edges.push_back({state.nodes[0].id,sum.id,1});state.edges.push_back({state.nodes[1].id,sum.id,1});state.outputs={sum.id};}
        PreparedGraph graph{snapshot(state),{48000,2,17,128},factory};CHECK(graph.latency().output==31&&graph.latency().compensation_applied);
        std::array<float,34> block{};std::size_t position=0;const auto before=allocations.load();
        while(position<200){const auto count=static_cast<std::uint32_t>(std::min<std::size_t>(1+position%17,200-position));block.fill(0);if(!position){block[0]=.125f;block[1]=-.25f;}probing=true;graph.process(block.data(),count);probing=false;
            for(std::uint32_t f=0;f<count;++f){CHECK(block[f*2]==(position+f==31?.25f:0.f));CHECK(block[f*2+1]==(position+f==31?-.5f:0.f));}position+=count;}
        CHECK(allocations.load()==before);block.fill(0);block[0]=.125f;graph.process(block.data(),1);graph.panic();block.fill(0);for(int i=0;i<40;++i){graph.process(block.data(),1);CHECK(block[0]==0&&block[1]==0);}
        auto bypass=state;bypass.nodes[0].bypass=true;CHECK(graph.enqueue_parameters(bypass));
        CHECK(graph.latency().output==31);graph.panic();position=0;
        while(position<80){block.fill(0);if(!position){block[0]=.125f;block[1]=-.25f;}probing=true;graph.process(block.data(),1);probing=false;CHECK(block[0]==(position==31?.25f:0.f));CHECK(block[1]==(position==31?-.5f:0.f));++position;}
        CHECK(allocations.load()==before);CHECK(graph.enqueue_parameters(state));
    }
    rejects([&]{PreparedGraph bad{snapshot(wire),{48000,2,17},[](const auto&){return std::make_unique<LatencyFixture>(262145);}};});
    auto g = two_nodes();
    for (auto& n : g.nodes) { n.parameters.clear(); n.processor_id = "mock"; }
    PreparedGraph serial{snapshot(g),{48000,2,8,128},[](const auto&) { return std::make_unique<MockProcessor>(80); }};
    CHECK(serial.latency().output == 160 && !serial.latency().live_safe);
    g.edges[1].from.reset(); g.outputs = {g.nodes[0].id,g.nodes[1].id};
    PreparedGraph parallel{snapshot(g),{48000,2,8,128},[](const auto& n) { return std::make_unique<MockProcessor>(n.id == mrs::Id{"gain"} ? 20U : 80U); }};
    CHECK(parallel.latency().output == 80 && !parallel.latency().parallel_paths_need_compensation && parallel.latency().compensation_applied && parallel.latency().live_safe);
    auto vst = demo_graph(); vst.nodes[0].format = ProcessorFormat::vst3;
    vst.nodes[0].parameters.clear(); vst.nodes[0].plugin.class_id = "0123456789ABCDEF0123456789ABCDEF";
    vst.nodes[0].plugin.component = {std::byte{1},std::byte{2}};
    vst.nodes[0].plugin.controller = {std::byte{3}};
    PreparedGraph mock_host{snapshot(vst),{48000,2,8},[](const auto&) { return std::make_unique<MockProcessor>(0); }};
    CHECK(mock_host.capture() == vst);
    rejects([&] { PreparedGraph real_host{snapshot(vst),{48000,2,8}}; }); // no SDK host yet
}
void engine() {
    auto processor = std::make_shared<PreparedGraph>(snapshot(),ProcessConfig{48000,2,8});
    auto asset = std::make_shared<mrs::audio::AudioData>(); asset->sample_rate = 48000; asset->channels = 1; asset->samples.assign(8,0.4F);
    mrs::audio::RenderGraph graph;
    graph.voices.push_back({asset,0,0,8,{{0,0,1},{0,1,1}}});
    graph.monitor = {{0,0,1},{0,1,1}}; graph.processors = processor;
    mrs::audio::AudioEngine audio; audio.prepare({48000,1,2,8},graph);
    std::array<float,8> input; input.fill(0.2F); std::array<float,16> output{};
    audio.process(input.data(),output.data(),8); CHECK(output[0] == 0.1F); // stopped monitoring still processed
    CHECK(audio.enqueue({mrs::audio::ControlKind::play}));
    audio.process(input.data(),output.data(),8); CHECK(std::abs(output[0]-0.3F)<0.00001F);
    processor->enqueue_parameter({"gain"},{0,0,4});
    audio.process(input.data(),output.data(),8); CHECK(output[0] == 0.8F); // playback source exhausted
    auto mismatch = graph;
    mismatch.processors = std::make_shared<PreparedGraph>(snapshot(),ProcessConfig{44100,2,8});
    rejects([&] { audio.prepare({48000,1,2,8},mismatch); });
    CHECK(audio.enqueue({mrs::audio::ControlKind::seek,0}));
    audio.process(input.data(),output.data(),8); CHECK(output[0] == 1 && audio.metrics().clipped_samples > 0);
}
void realtime() {
    PreparedGraph graph{snapshot(),{48000,2,128}};
    for (int i = 0; i < 1023; ++i) CHECK(graph.enqueue_midi({"mock-midi"},{0,MidiKind::note_on,0,60,100}));
    CHECK(!graph.enqueue_midi({"mock-midi"},{0,MidiKind::note_off,0,60,0}));
    std::array<float,256> audio{}; allocations = 0; probing = true;
    graph.process(audio.data(),128);
    probing = false; CHECK(allocations == 0);
    CHECK(graph.metrics().dropped_midi > 0 && graph.metrics().panics == 1);
    MidiOutput event; int panic_events = 0;
    while (graph.pop_midi_output(event)) { CHECK(event.event.kind == MidiKind::cc); ++panic_events; }
    CHECK(panic_events == 32);
    graph.enqueue_midi({"mock-midi"},{100,MidiKind::note_on,0,60,100});
    graph.process(audio.data(),64); CHECK(graph.metrics().invalid_events == 1 && graph.metrics().panics == 2);
    for (int i = 0; i < 1023; ++i) CHECK(graph.enqueue_parameter({"gain"},{0,0,1}));
    CHECK(!graph.enqueue_parameter({"gain"},{0,0,1}));
    graph.process(audio.data(),128); CHECK(graph.metrics().dropped_parameters > 0);
    // Output queue overflow remains explicit if the control pump stalls.
    for (int i = 0; i < 140; ++i) { graph.panic(); graph.process(audio.data(),128); }
    CHECK(graph.metrics().output_overflows > 0);
}

void filters() {
    using namespace mrs;
    const auto response=[](InsertKind kind,float db,double hz) {
        NativeInsert fx;fx.id=new_id();fx.kind=kind;fx.gain=db;
        PreparedGraph graph{snapshot(insert_graph(std::array{fx})),{48000,2,128}};
        std::array<float,256> audio{}; double sum{},reference{};
        for (int block=0;block<96;++block) {
            for (int f=0;f<128;++f) { const auto value=static_cast<float>(0.1*std::sin(2*3.141592653589793*hz*(block*128+f)/48000)); audio[static_cast<std::size_t>(f)*2]=value; audio[static_cast<std::size_t>(f)*2+1]=0; if (block>=32) reference+=value*value; }
            const auto before=allocations.load(); probing=true; graph.process(audio.data(),128); probing=false; CHECK(allocations.load()==before);
            for (int f=0;f<128;++f) { CHECK(std::isfinite(audio[static_cast<std::size_t>(f)*2]) && audio[static_cast<std::size_t>(f)*2+1]==0); if (block>=32) sum+=audio[static_cast<std::size_t>(f)*2]*audio[static_cast<std::size_t>(f)*2]; }
        }
        PreparedGraph restored{snapshot(graph.capture()),{48000,2,128}}; // opaque native state restore
        return std::sqrt(sum/reference);
    };
    CHECK(std::abs(response(InsertKind::lowpass,1,100)-1)<0.03); CHECK(response(InsertKind::lowpass,1,8000)<0.03);
    CHECK(response(InsertKind::highpass,1,100)<0.03); CHECK(response(InsertKind::highpass,1,8000)>0.95);
    CHECK(std::abs(response(InsertKind::eq,6,1000)-std::pow(10.0,6.0/20))<0.03);
    CHECK(std::abs(response(InsertKind::eq,0,1000)-1)<0.001);
    NativeInsert bypass;bypass.id=new_id();bypass.kind=InsertKind::lowpass;bypass.frequency=20;bypass.q=10;bypass.bypass=true; PreparedGraph wire{snapshot(insert_graph(std::array{bypass})),{8000,2,128}};
    std::array<float,256> audio{}; audio[0]=.25f; audio[1]=-.75f; const auto exact=audio; wire.process(audio.data(),128); CHECK(audio==exact);
    bypass.bypass=false; bypass.frequency=20000; PreparedGraph low_rate{snapshot(insert_graph(std::array{bypass})),{8000,2,128}};
    for (int n=0;n<8;++n) { low_rate.process(audio.data(),128); for (auto sample:audio) CHECK(std::isfinite(sample)); }
}

void channel_eq(){
    mrs::NativeInsert fx;fx.id={"channel-eq"};fx.kind=mrs::InsertKind::channel_eq;
    auto g=insert_graph(std::array{fx});PreparedGraph runtime{snapshot(g),{48000,2,128}};
    std::array<float,256> buffer{};buffer[0]=1;runtime.process(buffer.data(),128);CHECK(buffer[0]==1&&buffer[1]==0);CHECK(std::abs(eq_response_db(fx,1000,48000))<1e-8);
    fx.bands[2].gain=12;fx.bands[2].q=1;CHECK(std::abs(eq_response_db(fx,1000,48000)-12)<0.00001);
    fx.bands[0].enabled=true;fx.bands[0].frequency=200;fx.bands[4].enabled=true;fx.bands[4].frequency=5000;
    CHECK(eq_response_db(fx,20,48000)<-35&&eq_response_db(fx,18000,48000)<-25);
    auto changed=insert_graph(std::array{fx});CHECK(runtime.enqueue_parameters(changed));allocations=0;probing=true;
    for(int n=0;n<64;++n){for(std::size_t i=0;i<buffer.size();i+=2){buffer[i]=static_cast<float>(std::sin((n*128+i/2)*0.1));buffer[i+1]=0;}runtime.process(buffer.data(),128);for(std::size_t i=0;i<buffer.size();i+=2){if(!std::isfinite(buffer[i])||buffer[i+1]!=0)std::abort();}}
    probing=false;CHECK(allocations==0);
    fx.bypass=true;CHECK(runtime.enqueue_parameters(insert_graph(std::array{fx})));buffer.fill(0.25f);runtime.process(buffer.data(),128);for(auto v:buffer)CHECK(v==0.25f);
    fx.bypass=false;fx.bands[2].frequency=20000;fx.bands[2].q=10;PreparedGraph low{snapshot(insert_graph(std::array{fx})),{8000,2,128}};for(int n=0;n<64;++n){buffer.fill(0.25f);low.process(buffer.data(),128);for(auto v:buffer)CHECK(std::isfinite(v));}
    auto p=mrs::demo_project();p.tracks.front().inserts={fx};CHECK(mrs::deserialize(mrs::serialize(p))==p);
    CHECK(runtime.enqueue_parameters(changed));for(int n=0;n<62;++n)CHECK(runtime.enqueue_parameters(changed));CHECK(!runtime.enqueue_parameters(changed));runtime.process(buffer.data(),128);CHECK(runtime.enqueue_parameters(changed));
}

void mr_strip(){
    using namespace mrs;
    NativeInsert fx;fx.id={"mr-strip"};fx.kind=InsertKind::mr_strip;strip::defaults(fx);
    auto project=demo_project();project.tracks.front().inserts={fx};
    CHECK(deserialize(serialize(project))==project);
    auto g=insert_graph(std::array{fx});PreparedGraph runtime{snapshot(g),{48000,2,128}};
    CHECK(runtime.latency().output==0);
    std::array<float,256> buffer{};buffer[0]=1;runtime.process(buffer.data(),128);
    CHECK(buffer[0]==1&&buffer[1]==0);
    // Verify that the production processor, not just the lab-only implementation,
    // responds to the same parameters using the same DSP kernel.
    strip::set(fx,15,1000);strip::set(fx,16,6);strip::set(fx,17,1.5f);
    strip::set(fx,0,1);project.tracks.front().inserts={fx};
    CHECK(deserialize(serialize(project))==project);
    auto updated=insert_graph(std::array{fx});CHECK(runtime.enqueue_parameters(updated));
    double in=0,out=0;allocations=0;probing=true;
    for(int n=0;n<128;++n){for(unsigned f=0;f<128;++f){buffer[f*2]=float(.1*std::sin(2*3.141592653589793*1000*(n*128+f)/48000));buffer[f*2+1]=0;if(n>32)in+=buffer[f*2]*buffer[f*2];}
        runtime.process(buffer.data(),128);for(unsigned f=0;f<128;++f){if(!std::isfinite(buffer[2*f])||buffer[2*f+1]!=0)std::abort();if(n>32)out+=buffer[f*2]*buffer[f*2];}}
    probing=false;CHECK(allocations==0);CHECK(std::abs(10*std::log10(out/in)-6.)<.02);
    // Real pre/post audio from the live graph (not a synthetic display estimate).
    auto tap=find_strip_spectrum(runtime.instance_identity(),fx.id);CHECK(tap&&tap->sample_rate()==48000);
    StripSpectrumFrame frame;CHECK(!tap->latest(frame));tap->set_enabled(true);
    allocations=0;probing=true;
    for(int n=0;n<64;++n){for(unsigned f=0;f<128;++f){const auto v=float(.1*std::sin(2*std::numbers::pi*1000*(n*128+f)/48000));buffer[f*2]=v;buffer[f*2+1]=-v;}runtime.process(buffer.data(),128);}
    probing=false;CHECK(allocations==0);CHECK(tap->latest(frame));
    const auto spectrum=analyse_strip_spectrum(frame);
    const auto peak=std::max_element(spectrum.pre.begin(),spectrum.pre.end());
    const auto bin=static_cast<std::size_t>(std::distance(spectrum.pre.begin(),peak));
    CHECK(std::abs(double(bin)*48000/strip_fft_size-1000)<15);
    CHECK(*peak>-22&&*peak<-19);CHECK(std::abs(spectrum.post[bin]-spectrum.pre[bin]-6)<.15f);
    tap->set_enabled(false);CHECK(!tap->latest(frame));
    for(int n=0;n<36;++n){buffer.fill(.1f);runtime.process(buffer.data(),128);}
    CHECK(!tap->latest(frame));
    // Insert-level bypass must expose identical pre/post samples.
    fx.bypass=true;CHECK(runtime.enqueue_parameters(insert_graph(std::array{fx})));tap->set_enabled(true);
    for(int n=0;n<36;++n){buffer.fill(.2f);runtime.process(buffer.data(),128);}
    CHECK(tap->latest(frame));CHECK(frame.preLeft==frame.postLeft&&frame.preRight==frame.postRight);
    tap->set_enabled(false);fx.bypass=false;
    // EQ section bypass is independent of the host insert bypass.
    strip::set(fx,1,0);CHECK(runtime.enqueue_parameters(insert_graph(std::array{fx})));
    for(int n=0;n<32;++n){buffer.fill(.1f);runtime.process(buffer.data(),128);}
    for(float sample:buffer)CHECK(std::abs(sample-.1f)<.00001f);
    auto invalid=fx;invalid.parameters.push_back({0,0});rejects([&]{invalid.validate();});
    invalid=fx;invalid.parameters[0].value=3;rejects([&]{invalid.validate();});
}

void cab_ir(){
    using namespace mrs;NativeInsert fx;fx.id={"cab"};fx.kind=InsertKind::cab_ir;fx.ir.name="Known stereo kernel";fx.ir.channels=2;fx.ir.samples.assign(1400,0.f);
    fx.ir.samples[0]=.5f;fx.ir.samples[1]=-.25f;fx.ir.samples[2*127]=.125f;fx.ir.samples[2*128]=.25f;fx.ir.samples[2*255+1]=.5f;fx.ir.samples[2*256]=-.125f;fx.ir.samples[2*699]=.1f;
    auto state=insert_graph(std::array{fx});PreparedGraph graph{snapshot(state),{48000,2,257}};CHECK(graph.latency().output==0);
    std::vector<float> actual(2200);actual[0]=actual[1]=1;allocations=0;probing=true;
    for(std::size_t first=0;first<1100;){const auto count=std::min<std::size_t>(first%3==0?17:257,1100-first);graph.process(actual.data()+first*2,static_cast<std::uint32_t>(count));first+=count;}
    probing=false;CHECK(allocations==0);for(std::size_t i=0;i<actual.size();++i)CHECK(std::abs(actual[i]-(i<fx.ir.samples.size()?fx.ir.samples[i]:0.f))<2e-6f);
    // Dense reference convolution across partition boundaries, no L/R crosstalk.
    fx.ir.channels=1;fx.ir.samples.resize(531);for(std::size_t j=0;j<fx.ir.samples.size();++j)fx.ir.samples[j]=static_cast<float>(.02*std::cos(j*.13)*std::exp(-static_cast<double>(j)/100.));
    PreparedGraph dense{snapshot(insert_graph(std::array{fx})),{48000,2,113}};std::vector<float> input(1700),expected(1700);for(std::size_t f=0;f<400;++f)input[f*2]=static_cast<float>(.2*std::sin(f*.37));
    for(std::size_t f=0;f<850;++f){double value{};for(std::size_t j=0;j<fx.ir.samples.size()&&j<=f;++j)value+=fx.ir.samples[j]*input[(f-j)*2];expected[f*2]=static_cast<float>(value);}
    for(std::size_t f=0;f<850;f+=113)dense.process(input.data()+f*2,static_cast<std::uint32_t>(std::min<std::size_t>(113,850-f)));
    for(std::size_t j=0;j<input.size();++j)CHECK(std::abs(input[j]-expected[j])<2e-6f);
    auto captured=dense.capture();PreparedGraph restored{snapshot(captured),{48000,2,128}};CHECK(restored.latency().output==0);
    fx.ir.mix=0;PreparedGraph dry{snapshot(insert_graph(std::array{fx})),{48000,2,128}};std::array<float,256> buffer{};buffer.fill(.25f);dry.process(buffer.data(),128);for(auto v:buffer)CHECK(v==.25f);
    fx.ir.mix=1;fx.ir.invert=true;fx.gain=2;fx.ir.samples={.5f};PreparedGraph inverted{snapshot(insert_graph(std::array{fx})),{48000,2,128}};buffer.fill(.25f);inverted.process(buffer.data(),128);for(auto v:buffer)CHECK(std::abs(v+.25f)<1e-6f);
    fx.ir.invert=false;fx.gain=1;fx.ir.samples={1};auto wire=insert_graph(std::array{fx});PreparedGraph live{snapshot(wire),{48000,2,128}};fx.ir.mix=.3f;fx.ir.low_cut=100;fx.ir.high_cut=6000;fx.gain=.5f;CHECK(live.enqueue_parameters(insert_graph(std::array{fx})));allocations=0;probing=true;for(int n=0;n<100;++n){buffer.fill(.1f);live.process(buffer.data(),128);}probing=false;CHECK(allocations==0);for(float v:buffer)CHECK(std::isfinite(v));
    auto project=demo_project();project.tracks.front().inserts={fx};CHECK(deserialize(serialize(project))==project);
    fx.ir.sample_rate=24000;fx.ir.samples.assign(500,0.f);fx.ir.samples[200]=1;fx.ir.low_cut=20;fx.ir.high_cut=20000;fx.ir.mix=1;fx.gain=1;PreparedGraph resample{snapshot(insert_graph(std::array{fx})),{48000,1,128}};std::array<float,128> mono{};double integral{};std::size_t maximum{};float peak{};for(int n=0;n<10;++n){mono.fill(0);if(n==0)mono[0]=1;resample.process(mono.data(),128);for(std::size_t f=0;f<128;++f){integral+=mono[f];if(mono[f]>peak){peak=mono[f];maximum=n*128+f;}}}CHECK(maximum==400&&std::abs(integral-1)<.003);
    const auto response=[](float low,float high,double hz){NativeInsert filter;filter.id={"cab-filter"};filter.kind=InsertKind::cab_ir;filter.ir.samples={1};filter.ir.low_cut=low;filter.ir.high_cut=high;PreparedGraph runtime{snapshot(insert_graph(std::array{filter})),{48000,1,128}};std::array<float,128> wave{};double output{},reference{};for(int n=0;n<100;++n){for(std::size_t j=0;j<128;++j){wave[j]=static_cast<float>(.1*std::sin(2*3.141592653589793*hz*(n*128+j)/48000));if(n>32)reference+=wave[j]*wave[j];}runtime.process(wave.data(),128);if(n>32)for(float v:wave)output+=v*v;}return std::sqrt(output/reference);};CHECK(response(500,20000,50)<.12&&response(20,1000,10000)<.12&&response(20,20000,1000)>.99);
    auto invalid=fx;invalid.ir.samples.clear();rejects([&]{invalid.validate();});invalid=fx;invalid.ir.channels=3;rejects([&]{invalid.validate();});invalid=fx;invalid.ir.samples[0]=std::numeric_limits<float>::quiet_NaN();rejects([&]{invalid.validate();});invalid=fx;invalid.ir.low_cut=10000;invalid.ir.high_cut=5000;rejects([&]{invalid.validate();});
    auto truncated=cab_ir_state(fx.ir);truncated.component.pop_back();auto processor=cab_ir_factory();processor->prepare({48000,2,128});rejects([&]{processor->restore(truncated);});rejects([&]{PreparedGraph unsupported{snapshot(insert_graph(std::array{fx})),{384000,2,128}};});
}

}
int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("expected suite");
        const std::string suite = argv[1];
        if(suite=="mr_strip")mr_strip();else if(suite=="cab_ir")cab_ir();else if (suite == "channel_eq") channel_eq(); else if (suite == "filters") filters(); else if (suite == "midi") midi(); else if (suite == "model") model();
        else if (suite == "graph") graph(); else if (suite == "parameters") parameters();
        else if (suite == "state") state(); else if (suite == "latency") latency();
        else if (suite == "engine") engine(); else if (suite == "realtime") realtime();
        else throw std::runtime_error("unknown suite");
        std::cout << "PASS processing " << suite << '\n'; return 0;
    } catch (const std::exception& e) { probing = false; std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
