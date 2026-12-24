#pragma once

#include <algorithm>
#include <cmath>
#include "MidiGroove.h"

namespace ui::midi_groove {

// A gesture's anchor is rebased only when its sensitivity changes. This
// preserves the ordinary full-speed mapping, including subpixel rounding,
// without rescaling any movement already made before Shift was toggled.
class TimingDrag final {
public:
    void begin(Tick offset,double x,bool fine){
        startOffset=lastOffset=offset;
        anchorX=lastX=x;
        precise=fine;
    }
    Tick move(double x,bool fine,Tick grid,int pixelsPerStep){
        if(fine!=precise){
            // Rebase on the last rendered tick, not on the original mouse-down
            // value. This also discards any overshoot at the step's limits.
            startOffset=lastOffset;
            anchorX=lastX;
            precise=fine;
        }
        lastX=x;
        const auto fullRate=static_cast<double>(grid)/pixelsPerStep;
        // At least eight times finer, even on the coarsest grid no more than
        // one tick per logical pixel. Round once per anchored motion segment.
        const auto rate=precise?(std::min)(fullRate/8.0,1.0):fullRate;
        const auto delta=static_cast<Tick>(std::llround((x-anchorX)*rate));
        lastOffset=std::clamp(startOffset+delta,-grid/2,grid/2);
        return lastOffset;
    }
private:
    Tick startOffset{},lastOffset{};
    double anchorX{},lastX{};
    bool precise{};
};

} // namespace ui::midi_groove
