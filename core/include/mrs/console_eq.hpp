#pragma once

// Original console-style EQ. No vendor DSP or fitted coefficient tables.
// Filter equations: Audio EQ Cookbook (Robert Bristow-Johnson).
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <string_view>

namespace mrs::dsp {
class ConsoleEq {
public:
    // Persistent IDs must never be reordered. New models are appended.
    enum class Character : std::uint8_t { classic=0, focus=1, smooth=2 };
    struct Model {
        Character id;
        std::string_view key, name;
        double qScale, proportionalQ, shelfSlope;
    };
    static constexpr std::array<Model,3> models{{
        {Character::classic,"classic","Classic",1.,0.,.8},
        {Character::focus,"focus","Focus",1.,1./24.,1.},
        {Character::smooth,"smooth","Smooth",.68,0.,.55}
    }};
    struct Band {
        double hz{}, gain{}, q{1.0};
        bool bell{}, enabled{true};
    };
    struct Settings {
        Character character{Character::classic};
        double hp{40.0}, lp{16000.0};
        bool hpOn{}, lpOn{};
        std::array<Band,4> bands{{
            {100.0,0.0,0.707,false,true}, {500.0,0.0,1.0,true,true},
            {2500.0,0.0,1.0,true,true}, {8000.0,0.0,0.707,false,true}
        }};
    };
    static constexpr std::size_t channelLimit = 64;
    static constexpr std::size_t sectionCount = 6;
    static bool valid(const Settings& s) noexcept {
        if (static_cast<unsigned>(s.character)>=models.size() || !inRange(s.hp,20,20000)
            || !inRange(s.lp,20,20000)) return false;
        for (const auto& b:s.bands)
            if(!inRange(b.hz,20,20000) || !inRange(b.gain,-18,18) ||
               !inRange(b.q,0.25,8)) return false;
        return s.bands[1].bell && s.bands[2].bell;
    }

    bool prepare(double rate, const Settings& settings) noexcept {
        if(!inRange(rate,8000,384000) || !valid(settings)) return false;
        rate_=rate;
        ramp_=static_cast<unsigned>((std::max)(1.0,rate*0.010));
        settings_=settings; setTargets(); reset();
        return true;
    }
    bool configure(const Settings& settings) noexcept {
        if(!valid(settings)) return false;
        settings_=settings; setTargets();
        return true;
    }
    const Settings& settings() const noexcept { return settings_; }
    void reset() noexcept {
        for(auto& section:sections_) {
            section.current=section.target;
            section.remaining=0;
            section.z1.fill(0); section.z2.fill(0);
        }
    }
    // Interleaved float audio. No allocations or locks in process/configure.
    // A block boundary never resets filter state or smoothing.
    void process(std::span<float> audio, unsigned channels) noexcept {
        if(channels==0 || channels>channelLimit || audio.size()%channels!=0) return;
        for(std::size_t i=0;i<audio.size();i+=channels) {
            for(auto& s:sections_) s.advance();
            for(unsigned ch=0;ch<channels;++ch) {
                double x=std::isfinite(audio[i+ch]) ? audio[i+ch] : 0.;
                for(auto& s:sections_) {
                    if(s.remaining==0 && s.current.identity() && s.z1[ch]==0 && s.z2[ch]==0) continue;
                    x=s.process(x,ch);
                }
                audio[i+ch]=std::isfinite(x) && std::abs(x)<=(std::numeric_limits<float>::max)()
                    ? static_cast<float>(x) : 0.f;
            }
        }
    }
    // Steady-state response from the same coefficients used by the processor.
    double magnitudeDb(double hz) const noexcept {
        const double w=2*std::numbers::pi*std::clamp(hz,0.,rate_/2)/rate_;
        const auto z=std::polar(1.,-w), z2=z*z;
        double mag=1.;
        for(const auto& section:sections_) {
            const auto& c=section.target;
            mag*=std::abs((c.b0+c.b1*z+c.b2*z2)/(1.+c.a1*z+c.a2*z2));
        }
        return 20*std::log10((std::max)(1e-12,mag));
    }
private:
    struct Coefficients {
        double b0{1},b1{},b2{},a1{},a2{};
        bool identity() const noexcept { return b0==1. && b1==0. && b2==0. && a1==0. && a2==0.; }
        bool operator==(const Coefficients&) const = default;
        void approach(const Coefficients& t,double f) noexcept {
            b0+=(t.b0-b0)*f; b1+=(t.b1-b1)*f; b2+=(t.b2-b2)*f;
            a1+=(t.a1-a1)*f; a2+=(t.a2-a2)*f;
        }
    };
    struct Filter {
        Coefficients current{},target{};
        unsigned remaining{};
        std::array<double,channelLimit> z1{},z2{};
        void advance() noexcept {
            if(remaining==0) return;
            if(remaining==1) current=target;
            else current.approach(target,1./remaining);
            --remaining;
        }
        double process(double x,unsigned channel) noexcept {
            const auto& c=current;
            const double y=c.b0*x+z1[channel];
            const double next1=c.b1*x-c.a1*y+z2[channel];
            const double next2=c.b2*x-c.a2*y;
            if(!std::isfinite(y)||!std::isfinite(next1)||!std::isfinite(next2)) {
                z1[channel]=z2[channel]=0; return 0.;
            }
            z1[channel]=std::abs(next1)<1e-30?0.:next1;
            z2[channel]=std::abs(next2)<1e-30?0.:next2;
            return y;
        }
    };
    enum class Shape { hp,lp,peak,lowShelf,highShelf };
    Settings settings_{};
    std::array<Filter,sectionCount> sections_{};
    double rate_{48000};
    unsigned ramp_{480};
    static bool inRange(double x,double lo,double hi) noexcept {
        return std::isfinite(x)&&x>=lo&&x<=hi;
    }
    double effectiveQ(const Band& b) const noexcept {
        // Original musical profiles. The indicated gain and centre frequency
        // remain physical units; only bandwidth/shelf slope changes.
        const auto& model=models[static_cast<std::size_t>(settings_.character)];
        return std::clamp(b.q*model.qScale*(1.+std::abs(b.gain)*model.proportionalQ),.25,12.);
    }
    Coefficients make(Shape shape,double hz,double q,double db) const noexcept {
        if((shape==Shape::peak||shape==Shape::lowShelf||shape==Shape::highShelf)&&db==0) return {};
        const double w=2*std::numbers::pi*std::clamp(hz,1.,rate_*.475)/rate_;
        const double c=std::cos(w),s=std::sin(w),A=std::pow(10.,db/40.);
        double alpha=s/(2*q), b0{},b1{},b2{},a0{},a1{},a2{};
        if(shape==Shape::peak) {
            b0=1+alpha*A;b1=-2*c;b2=1-alpha*A;
            a0=1+alpha/A;a1=-2*c;a2=1-alpha/A;
        } else if(shape==Shape::hp||shape==Shape::lp) {
            const bool hp=shape==Shape::hp;
            b0=b2=(1+(hp?c:-c))*.5;b1=hp?-2*b0:2*b0;
            a0=1+alpha;a1=-2*c;a2=1-alpha;
        } else {
            // Monotone shelves (S <= 1). Profiles intentionally avoid
            // resonant overshoot; bell mode is available for that purpose.
            const double slope=models[static_cast<std::size_t>(settings_.character)].shelfSlope;
            alpha=s*.5*std::sqrt((A+1/A)*(1/slope-1)+2);
            const double t=2*std::sqrt(A)*alpha, plus=A+1,minus=A-1;
            if(shape==Shape::lowShelf) {
                b0=A*(plus-minus*c+t);b1=2*A*(minus-plus*c);b2=A*(plus-minus*c-t);
                a0=plus+minus*c+t;a1=-2*(minus+plus*c);a2=plus+minus*c-t;
            } else {
                b0=A*(plus+minus*c+t);b1=-2*A*(minus+plus*c);b2=A*(plus+minus*c-t);
                a0=plus-minus*c+t;a1=2*(minus-plus*c);a2=plus-minus*c-t;
            }
        }
        return {b0/a0,b1/a0,b2/a0,a1/a0,a2/a0};
    }
    void target(std::size_t i,Coefficients c) noexcept {
        auto& f=sections_[i];
        if(!(f.target==c)){ f.target=c;f.remaining=ramp_; }
    }
    void setTargets() noexcept {
        constexpr double butterworth=.7071067811865476;
        target(0,settings_.hpOn?make(Shape::hp,settings_.hp,butterworth,0):Coefficients{});
        for(std::size_t j=0;j<4;++j) {
            const auto& b=settings_.bands[j];
            const auto shape=b.bell?Shape::peak:(j==0?Shape::lowShelf:Shape::highShelf);
            target(j+1,b.enabled?make(shape,b.hz,effectiveQ(b),b.gain):Coefficients{});
        }
        target(5,settings_.lpOn?make(Shape::lp,settings_.lp,butterworth,0):Coefficients{});
    }
};
} // namespace mrs::dsp
