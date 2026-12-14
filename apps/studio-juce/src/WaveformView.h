#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <mrs/pitch.hpp>
#include <mrs/waveform.hpp>
#include <mrs/recording.hpp>
#include <algorithm>
#include <cmath>

namespace ui {
struct ArrangementWaveformPreview {
    const mrs::audio::Waveform* wave{};
    double offset{},framesPerPixel{};
    bool pending{},pitchPending{};
};
// A display-only fallback; never used to select playback or render PCM.
inline ArrangementWaveformPreview arrangeWaveformPreview(const mrs::Clip& clip,
        const mrs::audio::Waveform* rendered,const mrs::audio::Waveform* source,
        double offset,double framesPerPixel,bool pendingStretch){
    const bool pendingPitch=!rendered&&clip.pitch&&!clip.pitch->bypass&&
        std::any_of(clip.pitch->edits.begin(),clip.pitch->edits.end(),mrs::pitch::affects_audio);
    const bool pending=!rendered&&(pendingStretch||pendingPitch);
    if(pending){
        rendered=source;offset=static_cast<double>(clip.source_offset);
        if(pendingStretch&&clip.stretch){
            offset+=clip.stretch->window_begin;framesPerPixel/=clip.stretch->parameters.duration_ratio;
        }
    }
    return {rendered,offset,framesPerPixel,pending,pendingPitch};
}
// Message-thread, viewport-bounded anti-aliased envelope. Paths replace the old
// disconnected one-pixel columns; no PCM decoding or audio-thread changes.
template<class Query>
inline void drawPeakEnvelope(juce::Graphics& g,std::uint32_t channels,Query query,
                            juce::Rectangle<float> area,double sourceOffset,double samplesPerPixel) {
    const auto visible=area.getIntersection(g.getClipBounds().toFloat());
    if(visible.isEmpty()||area.getHeight()<=0||samplesPerPixel<=0)return;
    g.saveState();g.reduceClipRegion(area.getSmallestIntegerContainer());
    const int first=static_cast<int>(std::floor(visible.getX())),last=static_cast<int>(std::ceil(visible.getRight()));
    for(std::uint32_t channel=0;channel<channels;++channel){
        const float lane=area.getHeight()/channels,centre=area.getY()+lane*(channel+.5f),scale=lane*.45f;
        auto bounds=[&](int x){const double begin=sourceOffset+(x-area.getX())*samplesPerPixel;
            const auto peak=query(begin,begin+samplesPerPixel,channel);
            const float top=centre-std::clamp(peak.maximum,-1.f,1.f)*scale,bottom=centre-std::clamp(peak.minimum,-1.f,1.f)*scale;
            const float middle=(top+bottom)*.5f;
            return std::pair<float,float>{(std::min)(top,middle-.5f),(std::max)(bottom,middle+.5f)};};
        juce::Path envelope;envelope.startNewSubPath(static_cast<float>(first),bounds(first).first);
        for(int x=first+1;x<=last;++x)envelope.lineTo(static_cast<float>(x),bounds(x).first);
        for(int x=last;x>=first;--x)envelope.lineTo(static_cast<float>(x),bounds(x).second);
        envelope.closeSubPath();g.fillPath(envelope);
    }
    g.restoreState();
}
inline void drawWaveform(juce::Graphics& g,const mrs::audio::Waveform& wave,
                         juce::Rectangle<float> area,double offset,double samplesPerPixel,const mrs::Clip* faded=nullptr) {
    drawPeakEnvelope(g,wave.channels(),[&](double a,double b,std::uint32_t c){
        auto peak=wave.display(a,b,c);
        if(faded&&(faded->fade_in||faded->fade_out)){
            const auto fraction=std::clamp(((a+b)*.5-offset)/(samplesPerPixel*area.getWidth()),0.,1.);
            const auto frame=(std::min)(faded->length-1,static_cast<mrs::Sample>(fraction*static_cast<double>(faded->length)));
            const auto gain=mrs::audio_fade_gain(frame,faded->length,faded->fade_in,faded->fade_out,faded->fade_curves);
            peak.minimum*=gain;
            peak.maximum*=gain;
        }
        return peak;
    },area,offset,samplesPerPixel);
}
inline void drawRecordingWaveform(juce::Graphics& g,const mrs::audio::RecordPreview& wave,
                                  juce::Rectangle<float> area,double samplesPerPixel,double sourceOffset=0) {
    if(wave.peaks.empty()||!wave.channels||wave.bin_frames<=0)return;
    auto query=[&](double a,double b,std::uint32_t channel){
        if(b<=0||a>=wave.frames)return mrs::audio::Peak{};
        const auto count=wave.peaks.size()/wave.channels;
        const auto first=(std::min)(count-1,static_cast<std::size_t>((std::max)(0.,a)/wave.bin_frames));
        const auto last=(std::min)(count,static_cast<std::size_t>(std::ceil((std::min)(b,static_cast<double>(wave.frames))/wave.bin_frames)));
        auto peak=wave.peaks[first*wave.channels+channel];
        for(auto bin=first+1;bin<last;++bin){const auto other=wave.peaks[bin*wave.channels+channel];peak.minimum=(std::min)(peak.minimum,other.minimum);peak.maximum=(std::max)(peak.maximum,other.maximum);}
        return peak;};
    drawPeakEnvelope(g,wave.channels,query,area,sourceOffset,samplesPerPixel);
}
}
