#include "overview.h"
#include <windows.h>
#include <iostream>

namespace lab {
File resolve(String path) {
    return File::getCurrentWorkingDirectory().getChildFile(path);
}
void save(File file, const var& value) {
    auto stream = output(file.getParentDirectory(),file.getFileName());
    stream << JSON::toString(value, false, 15).replace("\r\n","\n");
    stream.close();
}
var read(File file) {
    var v;
    auto status = JSON::parse(file.loadFileAsString(), v);
    check(status.wasOk() && v.isObject(), "Bad JSON " + file.getFullPathName() + " " + status.getErrorMessage());
    return v;
}

var execute(File dir, const var& job) {
    auto report = object();
    auto path = job["plugin"].toString();
    auto id = job["classId"].toString();
    std::vector<VstPlugin> plugins;
    if (path.isNotEmpty()) {
        auto file = resolve(path);
        check(file.exists() && file.hasFileExtension("vst3"), "Missing VST3 " + path);
        plugins = probe_vst3(file.getFullPathName().toStdString());
        if (id.isNotEmpty()) std::erase_if(plugins, [&](const auto& p){return String(p.class_id) != id;});
        check(!plugins.empty(), "No matching VST3 class");
    }
    if (job["inspect"].isBool() && static_cast<bool>(job["inspect"])) {
        var list(juce::Array<var>{});
        for (auto& p : plugins) {
            auto meta = describe(p);
            try {
                Host host(p,48000,512,object());
                put(meta, "parameters", host.parameters());
            } catch (const std::exception& e) { put(meta, "error", String(e.what())); }
            list.append(meta);
        }
        put(report, "classes", list);
        return report;
    }
    Run run(job);
    int warmup = integer(job.getProperty("warmupBlocks",4), 1, 8192, "warmupBlocks");
    put(report, "warmupBlocks", warmup);
    put(report, "state", "fresh instance");
    put(report, "measuredChannel", "left");
    auto a = object(), b = object();
    Native native(job["native"], run.rate);
    auto left = render(native,run,a,-1,warmup);
    Samples right;
    if (path.isEmpty()) {
        check(job["reference"].isObject(), "Set plugin or native reference");
        Native reference(job["reference"], run.rate);
        right = render(reference,run,b,-1,warmup);
    } else {
        check(plugins.size()==1, "Use inspect and select classId");
        Host host(plugins.front(),run.rate,run.block,job["parameters"]);

        b = describe(plugins.front());
        int shift = integer(job["alignSamples"], -1, 1048576, "alignSamples");
        right = renderPlugin(host,run,b,shift,warmup);
        put(b, "parameters", host.parameters());
        if (run.signal=="impulse" && std::all_of(right.begin(), right.end(), [](float x){return x==0;}))
            put(b,"warning","Silent aligned impulse. Check latency, routing and plugin state.");
    }
    put(report, "native", a);
    put(report, "reference", b);
    analyse({dir,run,left,right,report});
    return report;
}

// No VST module is opened in the coordinator, even for discovery.
var isolated(File dir, const var& job, int timeout) {
    check(dir.createDirectory().wasOk(), "Cannot create " + dir.getFullPathName());
    save(dir.getChildFile("job.json"),job);
    auto result = dir.getChildFile("result.json");
    juce::ChildProcess child;
    auto exe = File::getSpecialLocation(File::currentExecutableFile);
    check(child.start(juce::StringArray{exe.getFullPathName(),"--worker",dir.getFullPathName()},0),
          "Cannot launch worker");
    if (!child.waitForProcessToFinish(timeout)) {
        child.kill();
        child.waitForProcessToFinish(2000);
        check(false, "Worker timeout");
    }
    auto code = child.getExitCode();
    if (code != 0 && dir.getChildFile("error.json").existsAsFile())
        check(false,read(dir.getChildFile("error.json"))["error"].toString());
    check(code==0 && result.existsAsFile(), "Worker failed, code " + String::toHexString(code));
    return read(result);
}

juce::Array<var> axis(const var& cfg, String key) {
    auto values = cfg.getProperty(key, {});
    check(values.isArray() && values.size()>0, "Empty or missing " + key);
    return *values.getArray();
}
int batch(const var& cfg, File out) {
    auto rates = axis(cfg,"rates"), blocks = axis(cfg,"blocks");
    auto signals = axis(cfg,"signals"), cases = axis(cfg,"cases");
    int timeout = integer(cfg.getProperty("timeoutMs",60000),100,600000,"timeoutMs");
    check(!out.exists() && out.createDirectory().wasOk(), "Choose a new output directory");
    auto summary = object();
    var entries(juce::Array<var>{});
    int index=0, failed=0;
    for (auto& spec : cases)
    for (auto& rate : rates)
    for (auto& block : blocks)
    for (auto& signal : signals) {
        auto job = object();
        put(job,"rate",rate);
        put(job,"block",block);
        put(job,"signal",signal);
        put(job,"name",spec["name"]);
        put(job,"native",spec["native"]);
        put(job,"reference",spec["reference"]);
        put(job,"parameters",spec.getProperty("parameters",object()));
        auto plugin = spec.getProperty("plugin",cfg.getProperty("plugin",""));
        check(plugin.isString(), "plugin must be a path");
        put(job,"plugin",plugin.toString().isEmpty() ? String{} : resolve(plugin).getFullPathName());
        put(job,"classId",spec.getProperty("classId",cfg.getProperty("classId","")));
        put(job,"alignSamples",spec.getProperty("alignSamples",cfg.getProperty("alignSamples",-1)));
        put(job,"warmupBlocks",cfg.getProperty("warmupBlocks",4));
        put(job,"samples",cfg.getProperty("samples",32768));
        put(job,"seed",cfg.getProperty("seed",42));
        put(job,"toneHz",cfg.getProperty("toneHz",1000));
        put(job,"levelDb",spec.getProperty("levelDb",cfg.getProperty("levelDb",-18)));
        auto key = String(++index).paddedLeft('0',4);
        auto entry = object();
        put(entry,"directory",key);
        put(entry,"conditions",job);
        try {
            put(entry,"result",isolated(out.getChildFile(key),job,timeout));
            std::cout << key << " OK\n";
        } catch (const std::exception& e) {
            ++failed;
            put(entry,"error",String(e.what()));
            std::cerr << key << " " << e.what() << '\n';
        }
        entries.append(entry);
    }
    put(summary,"runs",entries);
    put(summary,"failed",failed);
    save(out.getChildFile("summary.json"),summary);
    overview(out,entries,failed);
    std::cout << out.getChildFile("summary.json").getFullPathName() << '\n';
    return failed?1:0;
}
int dispatch(int argc, wchar_t** argv) {
    if (argc==3 && String(argv[1])=="--worker") {
        auto dir = resolve(argv[2]);
        check(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)), "COM initialization failed");
        juce::ScopeGuard guard([]{CoUninitialize();});
        try {
            save(dir.getChildFile("result.json"),execute(dir,read(dir.getChildFile("job.json"))));
            return 0;
        } catch (const std::exception& e) {
            auto failure = object();
            put(failure,"error",String(e.what()));
            save(dir.getChildFile("error.json"),failure);
            return 1;
        }
    }
    if (argc==4 && String(argv[1])=="run") return batch(read(resolve(argv[2])),resolve(argv[3]));
    if (argc==3 && String(argv[1])=="inspect") {
        auto job = object();
        put(job,"plugin",resolve(argv[2]).getFullPathName());
        put(job,"inspect",true);
        auto token = ".mr-inspect-" + juce::Uuid().toString();
        auto dir = File::getSpecialLocation(File::tempDirectory).getChildFile(token);
        if (!dir.createDirectory().wasOk() || !dir.getChildFile("probe").create().wasOk()) {
            dir.deleteRecursively();
            dir = resolve(token);
        }
        juce::ScopeGuard cleanup([&]{dir.deleteRecursively();});
        std::cout << JSON::toString(isolated(dir,job,60000),true) << '\n';
        return 0;
    }
    std::cout << "MR DSP Lab\n  mr_dsp_lab inspect plugin.vst3\n  mr_dsp_lab run scenario.json new-output-directory\n";
    return argc==2 && String(argv[1])=="--help" ? 0 : 2;
}
}
int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    try { return lab::dispatch(argc,argv); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
