#pragma once
#include <mrs/processing.hpp>
#include <mrs/mr_strip.hpp>

namespace mrs::processing {
class StripProcessor final : public IProcessor {
    mrs::strip::EqState state_;
    mrs::dsp::ConsoleEq eq_;
    std::array<float,mrs::strip::parameters.size()> values_{};
    std::uint32_t rate_{48000};
public:
    StripProcessor(){for(std::size_t i=0;i<values_.size();++i)values_[i]=mrs::strip::parameters[i].initial;}
    std::vector<ParameterInfo> parameters() const override {
        std::vector<ParameterInfo> out;out.reserve(values_.size());
        for(std::size_t i=0;i<values_.size();++i){
            const auto& d=mrs::strip::parameters[i];
            out.push_back({d.id,d.minimum,d.maximum,values_[i],true,d.name,false,d.steps});
        }
        return out;
    }
    void prepare(ProcessConfig config) override {
        rate_=config.sample_rate;
        if(!eq_.prepare(rate_,state_.effective()))throw std::invalid_argument("Invalid MR Strip rate/state");
    }
    void restore(const PluginState& s) override {
        if((!s.class_id.empty()&&s.class_id!="mrs.strip")||!s.component.empty()||!s.controller.empty())
            throw std::invalid_argument("Invalid MR Strip state");
    }
    PluginState capture() const override{PluginState s;s.class_id="mrs.strip";return s;}
    bool set_parameter(std::uint32_t id,float v) noexcept override {
        if(!mrs::strip::valid(id,v))return false;
        for(std::size_t i=0;i<values_.size();++i)if(mrs::strip::parameters[i].id==id){
            if(values_[i]==v)return true;
            if(!state_.set(id,v)||!eq_.configure(state_.effective()))return false;
            values_[i]=v;return true;
        }
        return false;
    }
    std::optional<float> parameter_value(std::uint32_t id)const noexcept override {
        for(std::size_t i=0;i<values_.size();++i)if(mrs::strip::parameters[i].id==id)return values_[i];
        return {};
    }
    std::uint32_t latency() const noexcept override{return 0;}
    bool anticipation_safe() const noexcept override{return true;}
    bool live_safe() const noexcept override{return true;}
    void warm() override{eq_.reset();}
    void reset()noexcept override{eq_.reset();}
    void reset_anticipation()noexcept override{eq_.reset();}
    void process(ProcessBlock block) noexcept override {
        std::size_t next=0;
        std::uint32_t frame=0;
        while(frame<block.frames){
            while(next<block.parameters.size()&&block.parameters[next].offset<=frame){
                const auto& p=block.parameters[next++];(void)set_parameter(p.id,p.value);
            }
            const auto end=next<block.parameters.size()?std::min(block.frames,block.parameters[next].offset):block.frames;
            if(end>frame){
                eq_.process(block.audio.subspan(std::size_t(frame)*block.channels,std::size_t(end-frame)*block.channels),block.channels);
                frame=end;
            }
        }
        for(auto event:block.midi)(void)block.midi_output.push(event);
    }
};
}
