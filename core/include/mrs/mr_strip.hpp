#pragma once
#include <mrs/core.hpp>
#include <mrs/console_eq.hpp>

namespace mrs::strip {
// IDs 0..99 are permanently reserved for EQ. Later modules own separate
// ranges; an EQ model switch never changes existing parameter identities.
enum class Unit { model, boolean, hz, db, ratio };
struct Parameter {
    std::uint32_t id;
    const char* name;
    Unit unit;
    float minimum, maximum, initial;
    std::uint32_t steps;
};
inline constexpr std::array<Parameter,24> parameters{{
    {0,"EQ Model",Unit::model,0,static_cast<float>(dsp::ConsoleEq::models.size()-1),0,static_cast<std::uint32_t>(dsp::ConsoleEq::models.size()-1)},
    {1,"EQ Enabled",Unit::boolean,0,1,1,1},
    {2,"High Pass Enabled",Unit::boolean,0,1,0,1},
    {3,"High Pass Frequency",Unit::hz,20,20000,40,0},
    {4,"Low Pass Enabled",Unit::boolean,0,1,0,1},
    {5,"Low Pass Frequency",Unit::hz,20,20000,16000,0},
    {10,"LF Frequency",Unit::hz,20,20000,100,0},
    {11,"LF Gain",Unit::db,-18,18,0,0},
    {12,"LF Q",Unit::ratio,.25f,8,.707f,0},
    {13,"LF Enabled",Unit::boolean,0,1,1,1},
    {14,"LF Bell",Unit::boolean,0,1,0,1},
    {15,"LMF Frequency",Unit::hz,20,20000,500,0},
    {16,"LMF Gain",Unit::db,-18,18,0,0},
    {17,"LMF Q",Unit::ratio,.25f,8,1,0},
    {18,"LMF Enabled",Unit::boolean,0,1,1,1},
    {20,"HMF Frequency",Unit::hz,20,20000,2500,0},
    {21,"HMF Gain",Unit::db,-18,18,0,0},
    {22,"HMF Q",Unit::ratio,.25f,8,1,0},
    {23,"HMF Enabled",Unit::boolean,0,1,1,1},
    {25,"HF Frequency",Unit::hz,20,20000,8000,0},
    {26,"HF Gain",Unit::db,-18,18,0,0},
    {27,"HF Q",Unit::ratio,.25f,8,.707f,0},
    {28,"HF Enabled",Unit::boolean,0,1,1,1},
    {29,"HF Bell",Unit::boolean,0,1,0,1}
}};
inline const Parameter* descriptor(std::uint32_t id) noexcept {
    const auto at=std::find_if(parameters.begin(),parameters.end(),[&](const auto& p){return p.id==id;});
    return at==parameters.end()?nullptr:&*at;
}
inline bool valid(std::uint32_t id,float value) noexcept {
    const auto* p=descriptor(id);
    return p&&std::isfinite(value)&&value>=p->minimum&&value<=p->maximum&&(!p->steps||std::floor(value)==value);
}
inline float value(const NativeInsert& fx,std::uint32_t id) {
    const auto* d=descriptor(id);
    if(!d)throw std::invalid_argument("Unknown MR Strip parameter");
    for(const auto& p:fx.parameters)if(p.id==id)return p.value;
    return d->initial;
}
inline void set(NativeInsert& fx,std::uint32_t id,float v) {
    if(!valid(id,v))throw std::invalid_argument("Invalid MR Strip parameter");
    for(auto& p:fx.parameters)if(p.id==id){p.value=v;return;}
    fx.parameters.push_back({id,v});
}
inline void defaults(NativeInsert& fx) {
    fx.parameters.clear();
    for(const auto& p:parameters)fx.parameters.push_back({p.id,p.initial});
}
struct EqState {
    dsp::ConsoleEq::Settings settings;
    bool enabled{true};
    bool set(std::uint32_t id,float v) noexcept {
        if(!valid(id,v))return false;
        switch(id) {
            case 0:settings.character=static_cast<dsp::ConsoleEq::Character>(static_cast<unsigned>(v));break;
            case 1:enabled=v==1;break;
            case 2:settings.hpOn=v==1;break;case 3:settings.hp=v;break;
            case 4:settings.lpOn=v==1;break;case 5:settings.lp=v;break;
            default:{
                auto& b=settings.bands[(id-10)/5];
                switch((id-10)%5) {
                    case 0:b.hz=v;break;case 1:b.gain=v;break;case 2:b.q=v;break;
                    case 3:b.enabled=v==1;break;case 4:b.bell=v==1;break;
                }
            }
        }
        return true;
    }
    dsp::ConsoleEq::Settings effective() const noexcept {
        auto cfg=settings;
        if(!enabled){cfg.hpOn=cfg.lpOn=false;for(auto& b:cfg.bands)b.enabled=false;}
        return cfg;
    }
};
inline EqState read(const NativeInsert& fx) {
    EqState result;
    for(const auto& p:parameters)if(!result.set(p.id,value(fx,p.id)))throw std::invalid_argument("Invalid MR Strip state");
    return result;
}
} // namespace mrs::strip
