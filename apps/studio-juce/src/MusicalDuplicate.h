#pragma once
#include "MusicalGrid.h"
#include <algorithm>
namespace ui {
// Shift the selection as one object, never quantize its individual events.
// For a group use the smallest musically meaningful period that covers its
// extent (including tails); bar spans follow the real meter map.
inline mrs::Tick musicalDuplicateDelta(const mrs::Timeline& time,mrs::Tick first,mrs::Tick last,
                                       std::size_t count,mrs::Tick visibleStep,bool avoidOverlap=false){
    if(first<0||last<=first||last>mrs::max_tick||!count||visibleStep<1)return 0;
    const auto span=last-first;
    if(count==1&&(!avoidOverlap||span<=visibleStep))return visibleStep;
    const auto bar=time.musical_position(first).bar;
    const auto origin=time.to_ticks({bar,1,0});
    const auto next=time.to_ticks({bar+1,1,0});
    const auto barLength=next-origin;
    // In short meters a quarter is not shorter than a bar. Sort the
    // alternatives before testing, and keep the minimum visible spacing.
    const auto minimum=std::max(span,visibleStep);
    auto best=mrs::max_tick;
    for(const auto candidate:{mrs::ppq,barLength/2,barLength})
        if(candidate>0&&candidate>=minimum&&candidate<=barLength)best=std::min(best,candidate);
    if(best!=mrs::max_tick)return best;
    if(minimum>mrs::max_tick-origin)return 0;
    const auto end=origin+minimum;
    auto boundary=time.musical_position(end).bar;
    auto boundaryTick=time.to_ticks({boundary,1,0});
    if(boundaryTick<end)boundaryTick=time.to_ticks({boundary+1,1,0});
    return boundaryTick>=end?boundaryTick-origin:0;
}
inline mrs::Tick nextArrangerGridDelta(const mrs::TimeMap& map,mrs::Tick tick,mrs::Tick spacing){
    const auto [left,right]=displayGridNeighbours(map,tick,spacing);
    const auto anchor=tick-left<=right-tick?left:right;
    if(anchor>=mrs::max_tick)return 0;
    const auto following=displayGridNeighbours(map,anchor+1,spacing).second;
    return following>anchor?following-anchor:0;
}
// Accept the effective grid spec, rather than a fixed divisor, so swing,
// tuplets and rounded fractional PPQ steps retain their phase.
template<class Grid> mrs::Tick nextNoteGridDelta(const Grid& grid,mrs::Tick tick){
    const auto anchor=grid.snap(tick);
    const auto index=grid.indexAt(anchor);
    for(auto candidate=index-2;candidate<=index+3;++candidate)
        if(grid.position(candidate)==anchor){
            const auto next=grid.position(candidate+1);
            if(next>anchor)return next-anchor;
        }
    return 0;
}
}
