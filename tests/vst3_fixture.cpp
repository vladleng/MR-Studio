#include <cmath>
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/common/pluginview.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include <windows.h>
#include <cstring>
#include <array>
#include <vector>
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstnoteexpression.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstprefetchablesupport.h"
extern void* moduleHandle;
bool InitModule(){wchar_t path[32768]{};GetModuleFileNameW(static_cast<HMODULE>(moduleHandle),path,32768);if(wcsstr(path,L"crash.vst3"))RaiseException(0xE0000042,EXCEPTION_NONCONTINUABLE,0,nullptr);if(wcsstr(path,L"hang.vst3"))Sleep(30000);return true;}
bool DeinitModule(){return true;}
using namespace Steinberg;
using namespace Steinberg::Vst;
static unsigned fixtureCreations{};
extern "C" __declspec(dllexport) unsigned mrsFixtureCreations(){return fixtureCreations;}
static unsigned fixtureRestores{};
extern "C" __declspec(dllexport) unsigned mrsFixtureRestores(){return fixtureRestores;}
static unsigned fixtureCaptures{};
extern "C" __declspec(dllexport) unsigned mrsFixtureCaptures(){return fixtureCaptures;}
static bool fixtureLatencyChanges{},fixtureRejectRestores{};
extern "C" __declspec(dllexport) void mrsFixtureLatencyChanges(unsigned enabled){fixtureLatencyChanges=enabled!=0;}
extern "C" __declspec(dllexport) void mrsFixtureRejectRestores(unsigned enabled){fixtureRejectRestores=enabled!=0;}
class Fixture final : public SingleComponentEffect, public IMidiMapping, public IKeyswitchController, public IPrefetchableSupport {
    EventBus* previewMidi_{};
    int32 preparedMode_{kRealtime};bool offlineOnly_{},constantTail_{},loadingInstrument_{},realtimeOnlyInstrument_{},resetOnOffline_{};
    unsigned loadingBlocks_{};
    bool returnedFromOffline_{}, rejectRealtimeReturn_{}, changeReturnLatency_{}, changeReturnState_{};
    char returnStateToken_{};
    bool active_{}, processing_{};
    const DWORD ownerThread_=GetCurrentThreadId();
    float savedLiveGain_{};
    float gain_{0.5f};bool activationReset_{},instrument_{},sustain_{},tempoContext_{},meterContext_{},largeState_{};float bend_{0.5f};
    std::array<std::array<float,128>,16> notes_{};std::array<std::array<bool,128>,16> keys_{};
public:
    tresult PLUGIN_API queryInterface(const TUID iid,void** obj) override{
        if(FUnknownPrivate::iidEqual(iid,IMidiMapping::iid))*obj=static_cast<IMidiMapping*>(this);
        else if(FUnknownPrivate::iidEqual(iid,IKeyswitchController::iid))*obj=static_cast<IKeyswitchController*>(this);
        else if(loadingInstrument_&&FUnknownPrivate::iidEqual(iid,IPrefetchableSupport::iid))
            *obj=static_cast<IPrefetchableSupport*>(this);
        else return SingleComponentEffect::queryInterface(iid,obj);
        SingleComponentEffect::addRef();
        return kResultOk;
    }
    int32 PLUGIN_API getKeyswitchCount(int32 bus,int16 channel) override {
        return bus==0&&channel==0?1:0;
    }
    tresult PLUGIN_API getKeyswitchInfo(int32 bus,int16 channel,int32 index,KeyswitchInfo& info) override {
        if(!getKeyswitchCount(bus,channel)||index!=0)return kResultFalse;
        info.keyswitchMin=12;info.keyswitchMax=13;info.keyRemapped=15;
        return kResultOk;
    }
    tresult PLUGIN_API getPrefetchableSupport(PrefetchableSupport& support) override {
        // Both samplers decline Prefetch. Only one accepts actual offline setup.
        support=kIsNeverPrefetchable;
        return kResultOk;
    }
    uint32 PLUGIN_API addRef() override{return SingleComponentEffect::addRef();}
    uint32 PLUGIN_API release() override{return SingleComponentEffect::release();}
    tresult PLUGIN_API getMidiControllerAssignment(int32 bus,int16,int16 cc,ParamID& id) override{if(!instrument_&&bus==0&&cc==11){id=100;return kResultOk;}if(!instrument_||bus!=0)return kResultFalse;if(cc==64)id=300;else if(cc==129)id=301;else if(cc==128)id=302;else return kResultFalse;return kResultOk;}
    static FUnknown* create(void*){++fixtureCreations;return static_cast<IComponent*>(new Fixture);}
    tresult PLUGIN_API initialize(FUnknown* context) override{auto result=SingleComponentEffect::initialize(context);if(result!=kResultOk)return result;wchar_t kindPath[32768]{};GetModuleFileNameW(static_cast<HMODULE>(moduleHandle),kindPath,32768);offlineOnly_=wcsstr(kindPath,L"offline-only.vst3")!=nullptr;largeState_=wcsstr(kindPath,L"large-state.vst3")!=nullptr;tempoContext_=wcsstr(kindPath,L"tempo-context")!=nullptr;meterContext_=wcsstr(kindPath,L"meter-context")!=nullptr;instrument_=wcsstr(kindPath,L"instrument.vst3")!=nullptr;loadingInstrument_=wcsstr(kindPath,L"loading-instrument.vst3")!=nullptr;realtimeOnlyInstrument_=wcsstr(kindPath,L"realtime-only-loading-instrument.vst3")!=nullptr;resetOnOffline_=wcsstr(kindPath,L"reset-on-offline-loading-instrument.vst3")!=nullptr;rejectRealtimeReturn_=wcsstr(kindPath,L"return-setup-failure-loading-instrument.vst3")!=nullptr;changeReturnLatency_=wcsstr(kindPath,L"return-latency-change-loading-instrument.vst3")!=nullptr;changeReturnState_=wcsstr(kindPath,L"return-state-change-loading-instrument.vst3")!=nullptr;if(wcsstr(kindPath,L"control-fx.vst3"))addEventInput(STR16("Control"),16);if(!instrument_)addAudioInput(STR16("Input"),SpeakerArr::kStereo);addAudioOutput(STR16("Output"),SpeakerArr::kStereo);if(!instrument_)addAudioInput(STR16("Sidechain"),SpeakerArr::kStereo,kAux,0);else {addEventInput(STR16("MIDI"),16);previewMidi_=addEventOutput(STR16("Preview MIDI"),16);parameters.addParameter(STR16("Sustain"),nullptr,0,0,ParameterInfo::kCanAutomate,300);parameters.addParameter(STR16("Bend"),nullptr,0,0.5,ParameterInfo::kCanAutomate,301);parameters.addParameter(STR16("Pressure"),nullptr,0,0,ParameterInfo::kCanAutomate,302);}parameters.addParameter(STR16("Gain"),nullptr,0,0.5,ParameterInfo::kCanAutomate,100);parameters.addParameter(STR16("Program"),nullptr,0,0,ParameterInfo::kIsProgramChange,200);wchar_t modulePath[32768]{};GetModuleFileNameW(static_cast<HMODULE>(moduleHandle),modulePath,32768);activationReset_=wcsstr(modulePath,L"activation-state.vst3")!=nullptr;if(wcsstr(modulePath,L"legacy-state.vst3"))for(ParamID id=1000;id<1300;++id)parameters.addParameter(STR16("Legacy control"),nullptr,0,0,ParameterInfo::kCanAutomate,id);return kResultOk;}
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* ins,int32 ni,SpeakerArrangement* outs,int32 no) override{if(ni!=(instrument_?0:2)||no!=1)return kResultFalse;return SingleComponentEffect::setBusArrangements(ins,ni,outs,no);}
    // The effect declares an auxiliary input but this fixture supports only the
    // main bus. Regression #484: ordinary hosting must not activate sidechains.
    tresult PLUGIN_API activateBus(MediaType type,BusDirection dir,int32 index,TBool state) override{
        if(type==kAudio&&index>0&&state)return kResultFalse;
        return SingleComponentEffect::activateBus(type,dir,index,state);
    }
    // Re-setting the program selector also reloads its default sound, even at the same value.
    tresult PLUGIN_API setParamNormalized(ParamID id,ParamValue value) override{if(id==200)gain_=0.5f;return SingleComponentEffect::setParamNormalized(id,value);}
    tresult PLUGIN_API getState(IBStream* s) override{++fixtureCaptures;if(largeState_){std::vector<char> payload(2u*1024u*1024u,0x5a);std::memcpy(payload.data(),&gain_,sizeof(gain_));return s->write(payload.data(),static_cast<int32>(payload.size()),nullptr);}if(changeReturnState_){const auto result=s->write(&gain_,sizeof(gain_),nullptr);if(result!=kResultOk)return result;return s->write(&returnStateToken_,sizeof(returnStateToken_),nullptr);}return s->write(&gain_,sizeof(gain_),nullptr);}
    tresult PLUGIN_API setState(IBStream* s) override{++fixtureRestores;loadingBlocks_=0;if(fixtureRejectRestores)return kInternalError;float v{};int32 n{};if(s->read(&v,sizeof(v),&n)!=kResultOk||n!=sizeof(v)||v<0||v>1)return kInvalidArgument;gain_=v;setParamNormalized(100,v);return kResultOk;}
    // SingleComponentEffect exposes controller state through distinct methods.
    tresult PLUGIN_API getEditorState(IBStream* s) override{return getState(s);}
    tresult PLUGIN_API setEditorState(IBStream* s) override{return setState(s);}
    tresult PLUGIN_API setComponentState(IBStream* s) override{return setState(s);}
    tresult PLUGIN_API setActive(TBool active) override {
        if(loadingInstrument_&&processing_)return kResultFalse;
        const auto result=SingleComponentEffect::setActive(active);
        if(result==kResultOk)active_=active;
        if(active&&activationReset_)gain_=.5f;
        if(active&&resetOnOffline_&&preparedMode_==kOffline)gain_=0.f;
        return result;
    }
    uint32 PLUGIN_API getLatencySamples() override{return loadingInstrument_?(returnedFromOffline_&&changeReturnLatency_?13u:0u):fixtureLatencyChanges&&gain_>.8f?15u:7u;}
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override{
        wchar_t path[32768]{};
        GetModuleFileNameW(static_cast<HMODULE>(moduleHandle),path,32768);
        constantTail_=wcsstr(path,L"constant-tail.vst3")!=nullptr;
        if(offlineOnly_&&setup.processMode!=kOffline)return kResultFalse;
        if(loadingInstrument_&&(GetCurrentThreadId()!=ownerThread_||active_||processing_||
                               setup.processMode==kPrefetch))return kResultFalse;
        if(realtimeOnlyInstrument_&&setup.processMode==kOffline)return kResultFalse;
        if(preparedMode_==kOffline&&setup.processMode==kRealtime){
            if(rejectRealtimeReturn_)return kResultFalse;
            returnedFromOffline_=true;
            if(changeReturnState_)returnStateToken_=static_cast<char>(1-returnStateToken_);
        }
        if(resetOnOffline_&&preparedMode_!=setup.processMode){
            if(setup.processMode==kOffline)savedLiveGain_=gain_;
            if(setup.processMode==kRealtime)gain_=savedLiveGain_;
        }
        preparedMode_=setup.processMode;
        return SingleComponentEffect::setupProcessing(setup);
    }
    tresult PLUGIN_API setProcessing(TBool processing) override {
        if(loadingInstrument_&&!active_)return kResultFalse;
        processing_=processing;
        return kResultOk;
    }
    tresult PLUGIN_API process(ProcessData& d) override{
        if(d.processMode!=preparedMode_||(loadingInstrument_&&(!active_||!processing_)))return kResultFalse;
        bool contextValid=true;
        if(tempoContext_){
            const auto tempoAt=[](int64 sample){return sample<100?120.:sample<200?90.:140.;};
            const auto quarterAt=[](int64 sample){return sample<100?sample*120./(60*48000):sample<200?4./960+(sample-100)*90./(60*48000):7./960+(sample-200)*140./(60*48000);};
            const auto* c=d.processContext;contextValid=c&&(c->state&ProcessContext::kTempoValid)&&(c->state&ProcessContext::kProjectTimeMusicValid)&&std::abs(c->tempo-tempoAt(c->projectTimeSamples))<1e-9&&std::abs(c->projectTimeMusic-quarterAt(c->projectTimeSamples))<1e-9;
            if(contextValid&&(c->state&ProcessContext::kPlaying)&&d.numSamples>0)contextValid=tempoAt(c->projectTimeSamples+d.numSamples-1)==c->tempo;
        }

        if(meterContext_){
            const auto* c=d.processContext;const auto signatureAt=[](int64 sample){return sample<180?std::pair{1,64}:sample<8820?std::pair{6,8}:std::pair{3,4};};
            contextValid=c&&(c->state&ProcessContext::kTimeSigValid)&&(c->state&ProcessContext::kBarPositionValid)&&(c->state&ProcessContext::kProjectTimeMusicValid);
            if(contextValid){const auto pair=signatureAt(c->projectTimeSamples);const double quarter=c->projectTimeSamples/2880.,base=c->projectTimeSamples<180?0.:c->projectTimeSamples<8820?.0625:3.0625,width=pair.first*4./pair.second;const auto bar=base+std::floor((quarter-base+1./5760)/width)*width;contextValid=c->timeSigNumerator==pair.first&&c->timeSigDenominator==pair.second&&std::abs(c->projectTimeMusic-quarter)<1e-9&&std::abs(c->barPositionMusic-bar)<1e-9;if((c->state&ProcessContext::kPlaying)&&d.numSamples>0)contextValid=contextValid&&signatureAt(c->projectTimeSamples+d.numSamples-1)==pair;}
        }

        if(instrument_){
            // A newly restored sampler misses early notes while its kit loads.
            const bool kitReady=!loadingInstrument_||loadingBlocks_>=3;
            if(loadingInstrument_&&d.numSamples>0&&!kitReady)++loadingBlocks_;
            for(int32 f=0;f<d.numSamples;++f){
                if(d.inputParameterChanges)for(int32 i=0;i<d.inputParameterChanges->getParameterCount();++i){auto q=d.inputParameterChanges->getParameterData(i);for(int32 j=0;j<q->getPointCount();++j){int32 offset{};ParamValue v{};if(q->getPoint(j,offset,v)!=kResultOk||offset!=f)continue;if(q->getParameterId()==300){sustain_=v>=0.5;if(!sustain_)for(int ch=0;ch<16;++ch)for(int n=0;n<128;++n)if(!keys_[ch][n])notes_[ch][n]=0;}else if(q->getParameterId()==301)bend_=static_cast<float>(v);else if(q->getParameterId()==100)gain_=static_cast<float>(v);}}
                if(d.inputEvents)for(int32 i=0;i<d.inputEvents->getEventCount();++i){Event e{};if(d.inputEvents->getEvent(i,e)!=kResultOk||e.sampleOffset!=f)continue;if(e.type==Event::kNoteOnEvent){if(!kitReady)continue;if(d.outputEvents && previewMidi_->isActive()) d.outputEvents->addEvent(e);notes_[e.noteOn.channel][e.noteOn.pitch]=e.noteOn.velocity;keys_[e.noteOn.channel][e.noteOn.pitch]=true;}else if(e.type==Event::kNoteOffEvent){keys_[e.noteOff.channel][e.noteOff.pitch]=false;if(!sustain_)notes_[e.noteOff.channel][e.noteOff.pitch]=0;}}
                float v=0;for(const auto& ch:notes_)for(float note:ch)v+=note;v*=gain_*(0.5f+bend_)*(contextValid?1.f:0.f);
                for(int32 c=0;c<d.outputs[0].numChannels;++c)d.outputs[0].channelBuffers32[c][f]=v;
            }d.outputs[0].silenceFlags=0;return kResultOk;
        }
        if(d.inputParameterChanges)for(int32 i=0;i<d.inputParameterChanges->getParameterCount();++i){auto q=d.inputParameterChanges->getParameterData(i);if(q->getParameterId()==100)for(int32 j=0;j<q->getPointCount();++j){int32 offset{};ParamValue value{};if(q->getPoint(j,offset,value)==kResultOk)gain_=static_cast<float>(value);}}
        for(int32 c=0;c<d.outputs[0].numChannels;++c)for(int32 f=0;f<d.numSamples;++f)d.outputs[0].channelBuffers32[c][f]=d.inputs[0].channelBuffers32[c][f]*gain_*(contextValid?1.f:0.f)+(constantTail_?.001f:0.f);d.outputs[0].silenceFlags=0;return kResultOk;
    }
    void edit(){setParamNormalized(100,0.75);if(componentHandler){componentHandler->beginEdit(100);componentHandler->performEdit(100,0.75);componentHandler->endEdit(100);}}
    class View final : public CPluginView{
        Fixture* owner_;HWND child_{};inline static int attachedViews_{};
        static LRESULT CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp){auto owner=reinterpret_cast<Fixture*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));if(msg==WM_COMMAND&&owner){if(LOWORD(wp)==2||LOWORD(wp)==3){
            owner->gain_=LOWORD(wp)==2?0.625f:0.875f;
            // Command 3 models a vendor preset with an opaque sound change and unchanged exposed parameters.
            if(LOWORD(wp)==2)owner->setParamNormalized(100,0.625);
            if(owner->componentHandler)owner->componentHandler->restartComponent(kParamValuesChanged);
        }else owner->edit();return 0;}return DefWindowProcW(hwnd,msg,wp,lp);}
    public:
        explicit View(Fixture* owner):owner_(owner){rect={0,0,320,120};owner_->addRef();}
        ~View() override{owner_->release();}
        tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override{return std::strcmp(type,kPlatformTypeHWND)==0?kResultOk:kResultFalse;}
        tresult PLUGIN_API attached(void* parent,FIDString type) override{if(isPlatformTypeSupported(type)!=kResultOk)return kResultFalse;WNDCLASSW cls{};cls.lpfnWndProc=proc;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"MRSVstFixtureEditor";RegisterClassW(&cls);child_=CreateWindowW(cls.lpszClassName,L"",WS_CHILD|WS_VISIBLE,0,0,320,120,static_cast<HWND>(parent),nullptr,cls.hInstance,nullptr);if(child_)++attachedViews_;SetWindowLongPtrW(child_,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(owner_));CreateWindowW(L"BUTTON",L"Set gain to 0.75",WS_CHILD|WS_VISIBLE,20,30,250,40,child_,reinterpret_cast<HMENU>(1),cls.hInstance,nullptr);return kResultOk;}
        tresult PLUGIN_API removed() override{if(child_){DestroyWindow(child_);if(--attachedViews_==0)UnregisterClassW(L"MRSVstFixtureEditor",GetModuleHandleW(nullptr));}child_=nullptr;return kResultOk;}
    };
    IPlugView* PLUGIN_API createView(FIDString name) override{return std::strcmp(name,ViewType::kEditor)==0?new View(this):nullptr;}
};
static const FUID uid(0x923044A1,0x68E94512,0xAD018284,0xC1B0BE32);
static const char* fixture_categories(){wchar_t file[32768]{};GetModuleFileNameW(static_cast<HMODULE>(moduleHandle),file,32768);return (wcsstr(file,L"instrument.vst3")&&!wcsstr(file,L"midi-effect"))||wcsstr(file,L"instrument-no-midi.vst3")?"Instrument|Synth":"Fx";}
BEGIN_FACTORY_DEF("MR Studio Tests","","vlad@example.invalid")
DEF_CLASS2(INLINE_UID_FROM_FUID(uid),PClassInfo::kManyInstances,kVstAudioEffectClass,"MRS Test Gain",Vst::kDistributable,fixture_categories(),"1.0",kVstVersionString,Fixture::create)
END_FACTORY
