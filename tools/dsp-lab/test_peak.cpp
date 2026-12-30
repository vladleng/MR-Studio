// Lab-only reference. A state-variable bell with a physical 17-sample delay.
// No dependency on the native biquad or analysis code.
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include <cmath>
#include <numbers>
#include <thread>

bool InitModule() { return true; }
bool DeinitModule() { return true; }
using namespace Steinberg;
using namespace Steinberg::Vst;

class Peak final : public SingleComponentEffect {
    static constexpr int delay = 17;
    struct Channel {
        double s1{}, s2{};
        float ring[delay]{};
    } channels[2];
    const std::thread::id owner = std::this_thread::get_id();
    int cursor{};
    double gain = .5;
public:
    static FUnknown* create(void*) { return static_cast<IComponent*>(new Peak); }
    tresult PLUGIN_API initialize(FUnknown* context) override {
        auto result = SingleComponentEffect::initialize(context);
        if (result != kResultOk) return result;
        addAudioInput(STR16("In"), SpeakerArr::kStereo);
        addAudioOutput(STR16("Out"), SpeakerArr::kStereo);
        parameters.addParameter(STR16("Bell gain"), nullptr, 0, .5, ParameterInfo::kCanAutomate, 10);
        return kResultOk;
    }
    tresult PLUGIN_API setActive(TBool) override { return kResultOk; }
    tresult PLUGIN_API setProcessing(TBool) override { return kResultOk; }
    uint32 PLUGIN_API getLatencySamples() override { return delay; }
    tresult PLUGIN_API process(ProcessData& data) override {
        // Some VST3 effects ignore automation when called on the UI thread.
        if (std::this_thread::get_id() == owner) return kResultFalse;
        if (auto* changes = data.inputParameterChanges) {
            for (int32 i=0; i<changes->getParameterCount(); ++i) {
                auto* queue = changes->getParameterData(i);
                int32 offset{};
                if (queue && queue->getParameterId()==10 && queue->getPointCount())
                    queue->getPoint(queue->getPointCount()-1, offset, gain);
            }
        }
        if (!data.numSamples) return kResultOk;
        if (data.numInputs!=1 || data.numOutputs!=1 || data.inputs[0].numChannels!=2 ||
            data.outputs[0].numChannels!=2 || data.symbolicSampleSize!=kSample32) return kResultFalse;
        const double g = std::tan(std::numbers::pi * 1500 / processSetup.sampleRate);
        const double A = std::pow(10., (24*gain-12)/40);
        const double k = 1/(2*A), norm = 1/(1+g*(g+k));
        data.outputs[0].silenceFlags = 0;
        for (int32 i=0; i<data.numSamples; ++i) {
            for (int ch=0; ch<2; ++ch) {
                auto& s = channels[ch];
                double x = data.inputs[0].channelBuffers32[ch][i];
                double band = (s.s1+g*(x-s.s2))*norm;
                s.s1 = 2*band-s.s1;
                s.s2 += 2*g*band;
                data.outputs[0].channelBuffers32[ch][i] = s.ring[cursor];
                s.ring[cursor] = static_cast<float>(x+k*(A*A-1)*band);
            }
            cursor = (cursor+1)%delay;
        }
        return kResultOk;
    }
};
static const FUID uid(0x7B569121,0xF5D14252,0xAB512E37,0x4475EE82);
BEGIN_FACTORY_DEF("MR DSP Lab Tests","","")
DEF_CLASS2(INLINE_UID_FROM_FUID(uid),PClassInfo::kManyInstances,kVstAudioEffectClass,
           "MR Lab Test Peak",Vst::kDistributable,"Fx|EQ","1.0",kVstVersionString,Peak::create)
END_FACTORY
