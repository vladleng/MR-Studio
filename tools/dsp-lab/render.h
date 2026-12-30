#pragma once
#include <juce_dsp/juce_dsp.h>
#include <mrs/vst3.hpp>
#include <mrs/console_eq.hpp>
#include <windows.h>
#include <chrono>
#include <future>
#include <random>
#include <numbers>

namespace lab {
using namespace mrs::processing;
using juce::var;
using juce::String;
using juce::File;
using juce::JSON;
using Samples = std::vector<float>;
constexpr double pi = std::numbers::pi;

inline void check(bool ok, String message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}
inline var object() { return new juce::DynamicObject(); }
inline void put(var& v, juce::Identifier key, var value) {
    v.getDynamicObject()->setProperty(key, value);
}
inline double number(var v, double lo, double hi, String name) {
    double x = static_cast<double>(v);
    check((v.isInt() || v.isInt64() || v.isDouble()) && x >= lo && x <= hi, "Invalid " + name);
    return x;
}
inline int integer(var v, int lo, int hi, String name) {
    double x = number(v, lo, hi, name);
    check(x == std::floor(x), "Expected integer " + name);
    return static_cast<int>(x);
}
struct Run {
    int rate, block, n;
    String signal;
    double level, tone;
    Samples input;
    explicit Run(const var& job) :
        rate(integer(job["rate"], 8000, 384000, "rate")),
        block(integer(job["block"], 1, 8192, "block")),
        n(integer(job["samples"], 1024, 1048576, "samples")),
        signal(job["signal"].toString()),
        level(std::pow(10., number(job["levelDb"], -100, 0, "levelDb") / 20)),
        tone(number(job["toneHz"], 1, .49 * rate, "toneHz")), input(n) {
        check((n & (n-1)) == 0, "samples must be a power of two");
        std::mt19937 rng(integer(job["seed"], 0, INT_MAX, "seed"));
        const double k = std::log(.45 * rate / 20.) / n;
        for (int i = 0; i < n; ++i) {
            double x = 0;
            if (signal == "impulse") x = i == 0;
            else if (signal == "sine") x = std::sin(2*pi*tone*i/rate);
            else if (signal == "sweep") x = std::sin(2*pi*20*std::expm1(k*i)/(rate*k));
            else if (signal == "noise") x = rng()/2147483648. - 1.;
            else if (signal == "step") x = (i*4/n) / 3.;
            else check(false, "Unknown signal " + signal);
            input[i] = static_cast<float>(x * level);
        }
    }
};

// Stereo, interleaved. The measured interval excludes preparation and file I/O.
struct Native {
    double b0=1, b1=0, b2=0, a1=0, a2=0;
    double z1[2]{}, z2[2]{};
    std::unique_ptr<mrs::dsp::ConsoleEq> console;
    Native(const var& spec, int rate) {
        auto type = spec["type"].toString();
        if (type == "console-eq") {
            using EQ = mrs::dsp::ConsoleEq;
            EQ::Settings cfg;
            auto character=spec.getProperty("model", "classic").toString();
            const auto key=character.toStdString();
            auto model=std::find_if(EQ::models.begin(),EQ::models.end(),[&](const auto& m){return m.key==key;});
            check(model!=EQ::models.end(),"Unknown EQ model");
            cfg.character=model->id;
            cfg.hpOn=static_cast<bool>(spec.getProperty("hpOn",false));
            cfg.lpOn=static_cast<bool>(spec.getProperty("lpOn",false));
            cfg.hp=number(spec.getProperty("hpHz",cfg.hp),20,20000,"hpHz");
            cfg.lp=number(spec.getProperty("lpHz",cfg.lp),20,20000,"lpHz");
            if(spec.hasProperty("bands")) {
                auto bands=spec["bands"].getArray();
                check(bands && bands->size()==4,"Expected four EQ bands");
                for(unsigned i=0;i<4;++i) {
                    const auto& b=(*bands)[static_cast<int>(i)];
                    check(b.isObject(),"Band must be an object");
                    auto& d=cfg.bands[i];
                    d.hz=number(b.getProperty("hz",d.hz),20,20000,"band hz");
                    d.gain=number(b.getProperty("gainDb",d.gain),-18,18,"band gain");
                    d.q=number(b.getProperty("q",d.q),.25,8,"band q");
                    d.bell=static_cast<bool>(b.getProperty("bell",d.bell));
                    d.enabled=static_cast<bool>(b.getProperty("enabled",true));
                }
            }
            console=std::make_unique<EQ>();
            check(console->prepare(rate,cfg),"Invalid console EQ settings");
            return;
        }
        double gain = number(spec.getProperty("gainDb", 0), -120, 48, "gainDb");
        if (type == "gain") {
            b0 = std::pow(10., gain/20);
            return;
        }
        double w = 2*pi*number(spec["hz"], 1, .49*rate, "hz")/rate;
        double alpha = std::sin(w)/(2*number(spec["q"], .05, 100, "q"));
        double c = std::cos(w);
        double A = type == "peak" ? std::pow(10., gain/40) : 1.;
        double d = 1 + alpha/A;
        a1 = -2*c/d;
        a2 = (1-alpha/A)/d;
        if (type == "peak") {
            b0 = (1+alpha*A)/d;
            b1 = a1;
            b2 = (1-alpha*A)/d;
        } else {
            check(type == "lowpass" || type == "highpass", "Unknown native type");
            check(gain == 0, "gainDb applies only to gain and peak");
            double sign = type == "lowpass" ? 1. : -1.;
            b0 = b2 = (1-sign*c)/(2*d);
            b1 = 2*sign*b0;
        }
    }
    void process(std::span<float> audio, int) {
        if (console) { console->process(audio,2); return; }
        int ch = 0;
        for (auto& sample : audio) {
            double x = sample, y = x*b0 + z1[ch];
            z1[ch] = x*b1 - y*a1 + z2[ch];
            z2[ch] = x*b2 - y*a2;
            sample = static_cast<float>(y);
            ch ^= 1;
        }
    }
};

inline var describe(const VstPlugin& p) {
    auto info = object();
    put(info, "name", String(p.name));
    put(info, "classId", String(p.class_id));
    put(info, "version", String(p.version));
    put(info, "vendor", String(p.vendor));
    return info;
}
struct Host {
    std::unique_ptr<IProcessor> fx;
    MidiBuffer midi;
    Host(const VstPlugin& p, int rate, int block, const var& settings) : sampleRate(rate) {
        NodeState node;
        node.processor_id = p.path;
        node.format = ProcessorFormat::vst3;
        node.plugin.class_id = p.class_id;
        fx = vst3_factory(node);
        fx->prepare({static_cast<unsigned>(rate), 2, static_cast<unsigned>(block)});
        check(settings.isObject(), "parameters must be an object");
        for (auto& item : settings.getDynamicObject()->getProperties()) {
            auto key = item.name.toString();
            auto id = key.getLargeIntValue();
            check(id >= 0 && id <= UINT32_MAX && key == String(id), "Invalid parameter ID " + key);
            auto value = static_cast<float>(number(item.value, 0, 1, key));
            check(fx->set_parameter(static_cast<unsigned>(id), value), "Unknown parameter " + key);
        }
        fx->warm();
    }
    var parameters() const {
        var list(juce::Array<var>{});
        for (auto& p : fx->parameters()) {
            auto param = object();
            put(param, "id", static_cast<juce::int64>(p.id));
            put(param, "name", String(p.name));
            put(param, "normalized", p.initial);
            put(param, "steps", static_cast<juce::int64>(p.steps));
            put(param, "automatable", p.automatable);
            put(param, "hidden", p.hidden);
            list.append(param);
        }
        return list;
    }
    int sampleRate;
    void process(std::span<float> audio, int position) {
        midi.clear();
        fx->process({audio, static_cast<unsigned>(audio.size()/2), 2, {}, {}, midi,
                     position, true, 120., 2.*position/sampleRate});
        if (fx->failed()) throw std::runtime_error("VST3 process failed");
    }
};

template<class Processor>
Samples render(Processor& processor, const Run& run, var& info, int overrideDelay = -1, int warmupBlocks = 4) {
    Samples buf(2*run.block), out(run.n);
    int position = 0;
    for (int i = 0; i < warmupBlocks; ++i) {
        std::fill(buf.begin(), buf.end(), 0.f);
        processor.process(buf, position);
        position += run.block;
    }
    int latency = 0;
    if constexpr (std::is_same_v<Processor, Host>)
        latency = static_cast<int>(processor.fx->quiescent_latency());
    check(latency >= 0 && latency <= 1048576, "Unsupported latency");
    int skip = overrideDelay < 0 ? latency : overrideDelay;
    put(info, "reportedLatency", latency);
    put(info, "alignedBy", skip);
    ULONG64 startCycles{}, endCycles{};
    bool hasCycles = QueryThreadCycleTime(GetCurrentThread(), &startCycles) != 0;
    double seconds = 0;
    using Clock = std::chrono::steady_clock;
    for (int i = 0; i < run.n + skip; i += run.block) {
        int frames = std::min(run.block, run.n + skip - i);
        for (int j = 0; j < frames; ++j)
            buf[2*j] = buf[2*j+1] = i+j < run.n ? run.input[i+j] : 0.f;
        auto start = Clock::now();
        processor.process(std::span<float>(buf).first(2*frames), position+i);
        seconds += std::chrono::duration<double>(Clock::now()-start).count();
        for (int j = 0; j < frames; ++j)
            if (i+j >= skip) out[i+j-skip] = buf[2*j];
    }
    if constexpr (std::is_same_v<Processor, Host>)
        check(processor.fx->quiescent_latency() == static_cast<unsigned>(latency), "Latency changed during render");
    // The thread counter also includes block copies and timing overhead.
    if (hasCycles && QueryThreadCycleTime(GetCurrentThread(), &endCycles))
        put(info, "renderCyclesPerFrame", double(endCycles-startCycles)/(run.n+skip));
    put(info, "processMs", seconds*1000);
    put(info, "realtimePercent", seconds*100*run.rate/(run.n+skip));
    return out;
}

// Keep VST3 processing off the controller thread. The owner services Windows
// messages while waiting and regains exclusive access before inspecting state.
inline Samples renderPlugin(Host& host, const Run& run, var& info, int shift, int warmup) {
    using namespace std::chrono_literals;
    auto task = std::async(std::launch::async, [&] {
        auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        juce::ScopeGuard guard([hr]{ if (SUCCEEDED(hr)) CoUninitialize(); });
        return render(host, run, info, shift, warmup);
    });
    while (task.wait_for(2ms) != std::future_status::ready) {
        MSG msg{};
        for (int i=0; i<64 && PeekMessageW(&msg,nullptr,0,0,PM_REMOVE); ++i) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return task.get();
}
}
