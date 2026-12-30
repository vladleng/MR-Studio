#include <mrs/console_eq.hpp>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>
using EQ=mrs::dsp::ConsoleEq;
static void check(bool v,const char* msg){if(!v)throw std::runtime_error(msg);}
static bool near(double a,double b,double e){return std::abs(a-b)<e;}
int main(){
    try{
        for(double rate:{44100.,48000.,96000.}){
            EQ eq;
            EQ::Settings cfg;
            check(eq.prepare(rate,cfg),"prepare");
            std::array<float,256> flat{};
            for(std::size_t n=0;n<flat.size();++n)flat[n]=float(std::sin(n*.31));
            const auto original=flat;
            eq.process(flat,2);check(flat==original,"flat exact PCM");
            cfg.bands[1]={1000,6,1.5,true,true};
            check(eq.prepare(rate,cfg),"peak prepare");
            check(near(eq.magnitudeDb(1000),6.,.001),"peak gain");
            const double classic=eq.magnitudeDb(2000);
            cfg.character=EQ::Character::focus;
            check(eq.prepare(rate,cfg),"focus prepare");
            const double focus=eq.magnitudeDb(2000);
            cfg.character=EQ::Character::smooth;
            check(eq.prepare(rate,cfg),"smooth prepare");
            const double smooth=eq.magnitudeDb(2000);
            check(focus<classic&&classic<smooth,"distinct bandwidth");
            check(near(eq.magnitudeDb(1000),6.,.001),"same physical gain");
            cfg.bands[1].gain=0; cfg.bands[0]={100,6,1,false,true};
            cfg.bands[3]={8000,-6,1,false,true};
            check(eq.prepare(rate,cfg),"shelves");
            check(near(eq.magnitudeDb(1),6.,.01),"LF shelf");
            check(near(eq.magnitudeDb(rate/2),-6.,.01),"HF shelf");
            cfg.bands[0].gain=cfg.bands[3].gain=0;
            cfg.hpOn=true; cfg.hp=100;cfg.lpOn=true;cfg.lp=12000;
            check(eq.prepare(rate,cfg),"cuts");
            check(near(eq.magnitudeDb(100),-3.0103,.02),"HP cutoff");
            check(near(eq.magnitudeDb(12000),-3.0103,.02),"LP cutoff");
            cfg.hpOn=cfg.lpOn=false;
            cfg.bands[1]={1000,6,1.5,true,true};
            EQ a,b;
            check(a.prepare(rate,cfg)&&b.prepare(rate,cfg),"block prepare");
            std::vector<float> x(8192),y;
            x[0]=1; y=x;
            a.process(x,2);
            for(std::size_t i=0;i<y.size();i+=128)b.process(std::span<float>(y).subspan(i,128),2);
            check(x==y,"block invariant");
            for(std::size_t i=1;i<x.size();i+=2)check(x[i]==0,"no crosstalk");
            a.reset();std::fill(x.begin(),x.end(),0.f);x[0]=1;a.process(x,2);
            check(x==y,"reset deterministic");
            // Stress time-varying controls, switching profiles and shelves.
            for(unsigned k=0;k<200;++k){
                cfg.character=static_cast<EQ::Character>(k%3);
                cfg.bands[0]={40.+k*3.,double(int(k%37)-18),.7,k%2==0,true};
                cfg.bands[1]={100.+k*70.,double(int(k%37)-18),.25+(k%30)*.25,true,true};
                cfg.bands[2]={11000.-k*40.,double(int(k%37)-18),1.2,true,true};
                cfg.bands[3]={5000.+k*50.,double(int(k%37)-18),.7,k%2==0,true};
                cfg.hpOn=k%3==0; cfg.lpOn=k%2==0;
                check(a.configure(cfg),"automation update");
                std::array<float,128> stereo{};
                for(std::size_t i=0;i<stereo.size();i+=2)stereo[i]=float(.1*std::sin((k*64+i/2)*.123));
                a.process(stereo,2);
                for(float s:stereo)check(std::isfinite(s)&&std::abs(s)<1000,"stable automation");
            }
            auto invalid=cfg;invalid.bands[0].hz=0;
            check(!a.configure(invalid),"invalid values rejected");
            invalid=cfg;invalid.bands[1].bell=false;
            check(!a.configure(invalid),"middle shelf rejected");
        }
        std::cout<<"PASS flat, frequency response, profiles, stereo isolation, reset, block parity, automation stability\n";
        return 0;
    } catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
