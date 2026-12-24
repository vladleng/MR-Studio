#include "../apps/studio-juce/src/MidiGroove.h"

#include <cstdlib>
#include <iostream>

using namespace ui::midi_groove;

int main() {
    const auto check = [](bool condition, const char* text) {
        if (!condition) { std::cerr << text << '\n'; std::exit(1); }
    };

    const auto performance = capture("Live hats", 120, 4, 480, {{479,90},{486,99},{600,54},{712,77},{837,0}});
    check(performance.steps[0].timing == 3 && performance.steps[0].velocity == 95, "deterministic rounded means");
    check(performance.steps[1].timing == 0 && performance.steps[1].velocity == 54, "real zero offset is not absence");
    check(performance.steps[2].timing == -8 && !performance.steps[3].velocity, "sparse extraction");
    auto event = apply(performance, 960, {960,60}, true, false);
    check(event.tick == 963 && event.velocity == 60, "timing only at a different origin");
    event = apply(performance, 960, {1084,99}, true, true);
    check(event.tick == 1080 && event.velocity == 54, "starts map against the straight grid");
    event = apply(performance, 960, {1320,66}, true, true);
    check(event.tick == 1320 && event.velocity == 66, "empty slot is unchanged");
    event = apply(performance, 960, {1440,60}, true, true);
    check(event.tick == 1443 && event.velocity == 95, "periodically repeat past first cycle");
    event = apply(performance, 960, {840,66}, true, true);
    check(event.tick == 840 && event.velocity == 66, "negative relative phase wraps to the previous cycle");
    event = apply(performance, 960, {420,66}, true, true);
    check(event.tick == 483 && event.velocity == 95, "half-step ties forward across loop boundary");

    const auto anticipatedDownbeat = capture("Pickup", 120, 4, 480, {{471,83}});
    check(anticipatedDownbeat.steps[0].timing == -9 && !anticipatedDownbeat.steps[3].timing,
          "an anticipated downbeat captures negative timing on step zero");
    event = apply(anticipatedDownbeat, 960, {955,65}, true, true);
    check(event.tick == 951 && event.velocity == 83, "wrapped step zero resolves to the same absolute downbeat");

    const Groove accents{"Hats \"up\" \\ Ритм", 120, {{std::nullopt,100},{},{std::nullopt,75},{}}};
    event = apply(accents, 0, {247,52}, true, true);
    check(event.tick == 247 && event.velocity == 75, "velocity-only template irrespective of flags");
    event = apply(performance, 480, {479,50}, false, true);
    check(event.tick == 479 && event.velocity == 95, "velocity does not move onset");
    event = apply(performance, 480, {479,50}, false, false);
    check(event.tick == 479 && event.velocity == 50, "both parameters off is a no-op");
    const auto maxTick = (std::numeric_limits<Tick>::max)();
    const auto minTick = (std::numeric_limits<Tick>::min)();
    const Groove overflow{"Overflow", 120, {{12,99}}};
    event = apply(overflow, maxTick, {maxTick,1}, true, true);
    check(event.tick == maxTick && event.velocity == 99, "overflowing onset stays while velocity is applied");
    event = apply(overflow, maxTick, {minTick,1}, false, true);
    check(event.tick == minTick && event.velocity == 99, "extreme anchor subtraction is safe");

    const auto lengths = capture("Length", 120, 4, 707, {{707,44,40},{712,60,61},{827,78}});
    check(lengths.steps[0].duration == 51 && !lengths.steps[1].duration, "mean positive durations, sparse duration");
    event = apply(lengths, 345, {345,32,12}, false, false, true);
    check(event.tick == 345 && event.velocity == 32 && event.duration == 51,
          "End Note alone starts from arbitrary first selection onset");
    event = apply(lengths, 345, {465,32,12}, true, true, true);
    check(event.tick == 465 && event.velocity == 78 && event.duration == 12,
          "preserve duration where the matching step has no duration value");
    event = apply(lengths, 345, {345,32,12}, true, true);
    check(event.duration == 12, "End Note is opt-in");
    const auto lengthArchive = encode({lengths, accents});
    const auto reopened = decode(lengthArchive);
    check(lengthArchive.rfind("MR_MIDI_GROOVE 2 ",0) == 0 && reopened.size() == 2 &&
          reopened.front().steps.front().duration == 51 && encode(reopened) == lengthArchive,
          "v2 round-trips optional duration alongside legacy-style templates");
    check(decode("MR_MIDI_GROOVE 2 1 \"Foo\" 120 1 4 0 0 0").empty(), "reject zero duration with a duration flag");
    check(decode("MR_MIDI_GROOVE 2 1 \"Foo\" 120 1 0 0 0 40").empty(), "reject unflagged duration");
    check(decode("MR_MIDI_GROOVE 2 1 \"Foo\" 120 1 4 0 0 1000000000001").empty(), "reject duration above the project limit");

    const auto encoded = encode({performance, accents});
    const auto decoded = decode(encoded);
    check(encoded.rfind("MR_MIDI_GROOVE 1 ",0) == 0 && decoded.size() == 2 && !decoded.front().steps.front().duration && encode(decoded) == encoded, "names, flags and sparse values round-trip");
    bool parsed = false;
    check(decode("MR_MIDI_GROOVE 1 0\r\n", &parsed).empty() && parsed,
          "a valid empty archive with Windows line endings is distinguishable from damage");
    check(decode("MR_MIDI_GROOVE 1 0\r\ncorrupt", &parsed).empty() && !parsed,
          "trailing corruption still fails closed, even for an empty archive");
    check(decode("", &parsed).empty() && !parsed, "an empty file is not a valid archive");
    check(decode(encoded + " extra").empty(), "reject trailing junk");
    check(decode(encoded.substr(0,encoded.size()-4)).empty(), "reject truncated library atomically");
    check(decode("MR_MIDI_GROOVE 4 1").empty(), "reject unknown version");
    check(!decoded.front().sourceMeter && !reopened.front().sourceMeter, "old archives have no inferred source meter");
    auto inSixEight = lengths;
    inSixEight.sourceMeter = Meter{6,8};
    const auto meterArchive = encode({inSixEight, accents});
    const auto meters = decode(meterArchive);
    check(meterArchive.rfind("MR_MIDI_GROOVE 3 ",0) == 0 && meters.size() == 2 &&
          meters.front().sourceMeter == Meter{6,8} && !meters.back().sourceMeter &&
          meters.front().steps.front().duration == 51 && encode(meters) == meterArchive,
          "v3 round trips optional source meter, duration and unknown meter");
    check(decode("MR_MIDI_GROOVE 3 1 \"Foo\" 120 1 4 3 0 0 0 0").empty(), "reject invalid denominator");
    check(decode("MR_MIDI_GROOVE 3 1 \"Foo\" 120 1 0 4 0 0 0 0").empty(), "reject incomplete source meter");
    check(decode("MR_MIDI_GROOVE 3 1 \"Foo\" 120 1 65 4 0 0 0 0").empty(), "reject invalid numerator");
    check(decode("MR_MIDI_GROOVE 3 1").empty(), "reject truncated source meter archive");
    check(encode({lengths, accents}) == lengthArchive && encode({performance, accents}) == encoded,
          "legacy encodings remain byte-identical without source meter");
    check(decode("MR_MIDI_GROOVE 1 257").empty(), "reject unbounded groove count");
    check(decode("MR_MIDI_GROOVE 1 1 \"Foo\" 120 4097").empty(), "reject unbounded step count");
    check(decode("MR_MIDI_GROOVE 1 1 Foo 120 1 3 2 60").empty(), "reject unquoted name");
    check(decode("MR_MIDI_GROOVE 1 1 \"Foo\" 120 1 3 61 60").empty(), "reject impossible timing offset");
    check(decode("MR_MIDI_GROOVE 1 1 \"Foo\" 120 1 2 0 128").empty(), "reject invalid velocity");
    check(decode("MR_MIDI_GROOVE 1 1 \"Foo\" 120 1 0 8 0").empty(), "reject values without flags");
    // The old archives must be preserved without guessing a category or folder.
    for (const auto& archive : {encoded, lengthArchive, meterArchive}) {
        const auto legacy = decodeLibrary(archive, &parsed);
        check(parsed && legacy.grooves.size()==2 && legacy.folders.empty() &&
              legacy.grooves.front().kind==Kind::unassigned && legacy.grooves.front().folder.empty() &&
              visibleIn(legacy.grooves.front(), Kind::pianoRoll) &&
              visibleIn(legacy.grooves.front(), Kind::drumGrid) &&
              encodeLibrary(legacy)==archive,
              "v1/v2/v3 preserve unassigned templates and original format bytes");
    }
    auto piano = inSixEight;
    piano.kind=Kind::pianoRoll; piano.folder="Swing";
    auto drum = accents;
    drum.kind=Kind::drumGrid; drum.folder="Swing";
    const Library grouped{{piano, drum, performance},
                          {{Kind::pianoRoll,"Swing"},{Kind::drumGrid,"Swing"},{Kind::drumGrid,"Empty \"папка\" \\"}}};
    const auto groupedArchive=encodeLibrary(grouped);
    const auto groups=decodeLibrary(groupedArchive,&parsed);
    check(parsed && groupedArchive.rfind("MR_MIDI_GROOVE 4 3 3\n",0)==0 &&
          encodeLibrary(groups)==groupedArchive && groups.folders==grouped.folders &&
          groups.grooves.size()==3 && groups.grooves[0].kind==Kind::pianoRoll &&
          groups.grooves[1].kind==Kind::drumGrid && groups.grooves[1].folder=="Swing" &&
          groups.grooves[2].kind==Kind::unassigned &&
          groups.grooves[0].sourceMeter==Meter{6,8} &&
          groups.grooves[0].steps[0].duration==51 && !groups.grooves[1].steps[1].velocity,
          "v4 round-trips empty independent folders, category, source meter and sparse attributes");
    check(visibleIn(groups.grooves[0],Kind::pianoRoll) && !visibleIn(groups.grooves[0],Kind::drumGrid) &&
          visibleIn(groups.grooves[1],Kind::drumGrid) && !visibleIn(groups.grooves[1],Kind::pianoRoll),
          "typed templates are visible only in their chosen editor");
    const auto vectorTyped=decode(encode({piano,drum}),&parsed);
    check(parsed && vectorTyped.size()==2 && vectorTyped[0].kind==Kind::pianoRoll &&
          vectorTyped[1].folder=="Swing", "legacy vector API also preserves typed groove records");
    Library foldersOnly{{},grouped.folders};
    const auto emptyGrouped=decodeLibrary(encodeLibrary(foldersOnly),&parsed);
    check(parsed && emptyGrouped.grooves.empty() && emptyGrouped.folders==grouped.folders,
          "empty folders persist even after deleting every groove");
    auto moved=groups;
    moved.grooves[0].kind=Kind::drumGrid;
    moved.grooves[0].folder=grouped.folders[2].name;
    const auto movedRoundtrip=decodeLibrary(encodeLibrary(moved),&parsed);
    check(parsed && movedRoundtrip.grooves[0].folder==grouped.folders[2].name &&
          movedRoundtrip.folders==grouped.folders && movedRoundtrip.grooves[0].steps[0].duration==51,
          "explicit move to another category preserves old folders and groove contents");
    auto invalid=grouped;
    invalid.grooves[0].folder="Unknown folder";
    check(!valid(invalid),"reject missing category-specific folder references");
    invalid=grouped; invalid.grooves[0].kind=Kind::unassigned;
    check(!valid(invalid),"reject unassigned templates with folder");
    invalid=grouped; invalid.folders.push_back(grouped.folders[0]);
    check(!valid(invalid),"reject duplicates of same folder name within same category");
    invalid=grouped; invalid.grooves[0].name=invalid.grooves[1].name;
    check(!valid(invalid),"reject duplicate template names across categories");
    invalid=grouped; invalid.folders[0].name="  ";
    bool rejected=false;
    try{(void)encodeLibrary(invalid);}catch(const std::invalid_argument&){rejected=true;}
    check(rejected,"reject invalid folder before serialization");
    const std::string invalidV4[]={
        "MR_MIDI_GROOVE 4 0 257",
        "MR_MIDI_GROOVE 4 0 1 0 \"No category\"",
        "MR_MIDI_GROOVE 4 0 1 3 \"Invalid category\"",
        "MR_MIDI_GROOVE 4 0 1 1 notQuoted",
        "MR_MIDI_GROOVE 4 0 2 1 \"Same\" 1 \"Same\"",
        "MR_MIDI_GROOVE 4 1 0 \"Foo\" 120 1 0 0 7 \"\" 0 0 0 0",
        "MR_MIDI_GROOVE 4 1 1 1 \"Swing\" \"Foo\" 120 1 0 0 2 \"Swing\" 0 0 0 0",
        "MR_MIDI_GROOVE 4 1 0 \"Foo\" 120 1 4 3 1 \"\" 0 0 0 0",
        "MR_MIDI_GROOVE 4 1 0 \"Foo\" 120 1 0 0 1 \"\" 0 0 0 5",
        "MR_MIDI_GROOVE 4 0 1 1 \"Folder\" trailing",
        "MR_MIDI_GROOVE 4 1 0 \"Foo\" 120 1 0 0 1 \"\""
    };
    for (const auto& malformed : invalidV4) {
        const auto bad=decodeLibrary(malformed,&parsed);
        check(!parsed && bad.grooves.empty() && bad.folders.empty(),"v4 corruption rejected atomically");
    }
    const auto truncatedGroups=decodeLibrary(groupedArchive.substr(0,groupedArchive.size()-4),&parsed);
    check(!parsed && truncatedGroups.grooves.empty() && truncatedGroups.folders.empty(),
          "truncation cannot expose a partial typed library");
    std::cout << "MIDI groove tests passed\n";
}
