#pragma once
#include <mrs/midi_input.hpp>

namespace mrs::desktop {
inline bool arranger_control_note(const ArrangerMidiInputRoute& route,processing::MidiEvent event){
    using Kind=processing::MidiKind;
    // A shared port also feeds inactive tracks. Their keyswitches must not
    // edit the project or restart audio while another instrument is played.
    return route.monitor&&!route.bass&&route.instance&&(event.kind==Kind::note_on||event.kind==Kind::note_off)&&
        audio::is_arranger_keyswitch(route.clip_playback?SmartArrangerInput::track:
            route.melody?SmartArrangerInput::live_melody:SmartArrangerInput::live_direct,event.data1);
}
}
