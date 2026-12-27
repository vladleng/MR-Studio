#include "GrooveArticulation.h"
#include <fstream>
#include <iostream>
#include <iterator>

namespace riff=ui::groove_riff;
void check(bool good,const char* message){if(!good)throw std::runtime_error(message);}
template<class F> void reject(F f){bool rejected=false;try{f();}catch(const std::invalid_argument&){rejected=true;}check(rejected,"Invalid riff accepted");}
int main(int argc,char** argv){try{
    // Isolated events exercise the format; no vendor phrases or content are fixtures.
    const auto modern=riff::importAmple(R"(<Riff Ver="2.1" PPQBase="480" Time-Signature="3/4" Measures="1" Tempo="90" Key="Am" loopMode="true" loopStart="0" loopEnd="1440"><Chord RootNote="A" ChordType="minor" BassNote="A" Begin="0" End="1440"/><String ID="2"><Note Begin="17" End="61" NoteID="48" Fret="0" Velocity="65" Off-Velocity="31" Articulation="Sus" Legato="Legato Slide" Muted="False" Extra="keep"/></String></Riff>)","Modern");
    check(modern.events.size()==1&&modern.events.front().pitch==48&&modern.events.front().start==34&&modern.events.front().end==122,"PPQ conversion or pitch");
    check(modern.length==2880&&modern.loopEnd==2880&&modern.chords.size()==1&&modern.chords.front().quality=="minor","meter, chord or loop");
    check(modern.events.front().legato=="legato-slide"&&modern.events.front().source.at("Extra")=="keep"&&modern.events.front().releaseVelocity==31,"source technique preservation");
    check(riff::decode(riff::encode(modern))==modern,"PPQ round-trip");
    const auto sourceMarkers=riff::sourceChordMarkers(modern);
    check(sourceMarkers.size()==1&&sourceMarkers[0].start==0&&sourceMarkers[0].end==modern.length&&
        sourceMarkers[0].symbol=="Am"&&sourceMarkers[0].harmony&&sourceMarkers[0].harmony->root==9&&
        sourceMarkers[0].key&&sourceMarkers[0].key->root==9,"Exact imported source chord and key");
    auto unknownChord=modern;unknownChord.chords.front().quality="other";
    check(!riff::sourceChordMarkers(unknownChord).front().harmony,"Unknown source chord is not inferred");
    auto slashChord=modern;slashChord.chords.front().quality="Maj";slashChord.chords.front().bass="E";
    check(riff::sourceChordMarkers(slashChord).front().symbol=="A/E"&&
          riff::sourceChordMarkers(slashChord).front().harmony->bass==4,"Explicit BRiff slash chord");
    const auto legacyText=R"(<Riff Time-Signature="8/4" Quantize="1/16" Tempo="100" Chord="Cm7"><Measure ID="1"><String ID="4"><Note Begin="32" End="32" Fret="2" Velocity="72" Off-Velocity="0" Articulation="PM" Legato="No Legato" Duration-Percentage="50" Bend-Type="No Bend"/></String></Measure></Riff>)";
    auto legacy=riff::importAmple(legacyText,"Legacy");check(legacy.events.front().kind==riff::EventKind::unresolved&&!legacy.events.front().pitch&&!legacy.warnings.empty(),"Unknown tuning must not guess pitch");
    check(legacy.events.front().start==7440&&legacy.events.front().end==7680&&legacy.length==7680,"Inclusive one-based legacy positions");
    check(legacy.events.front().source.at("Duration-Percentage")=="50"&&legacy.events.front().articulation=="palm-mute"&&legacy.chords.front().symbol=="Cm7","Legacy source metadata lost");
    auto resolved=riff::importAmple(legacyText,"Legacy",{"Explicit source",{{4,28}}});check(resolved.events.front().pitch==30&&resolved.events.front().kind==riff::EventKind::note&&resolved.warnings.empty(),"Explicit tuning");check(riff::decode(riff::encode(resolved))==resolved,"Legacy round-trip");
    auto effect=riff::importAmple(R"(<Riff Time-Signature="4/4" Quantize="1/8"><Measure ID="2"><Note Begin="1" End="1" Articulation="Slap Left" FX="1" Velocity="80" Off-Velocity="0"/></Measure></Riff>)","FX");check(effect.events.front().kind==riff::EventKind::unpitched&&!effect.events.front().pitch&&!effect.events.front().stringId&&effect.events.front().start==3840&&effect.events.front().end==4320,"Unpitched event must not invent a note");check(riff::decode(riff::encode(effect))==effect,"Effect round-trip");
    reject([]{riff::importAmple("<!DOCTYPE Riff [<!ENTITY x SYSTEM 'file:///etc/passwd'>]><Riff>&x;</Riff>","Unsafe");});
    reject([]{riff::importAmple("<Riff Time-Signature='4/4' Quantize='1/16'><Measure ID='1'><String ID='1'><Note Begin='0' End='0' Velocity='1'/></String></Measure></Riff>","Invalid");});
    reject([]{riff::decode("<MRGroove schema='2'/>");});reject([]{riff::importAmple(std::string(riff::maxSourceBytes+1,'x'),"Oversize");});
    const auto temp=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("mrs-groove-riff-test","");
    struct Cleanup {juce::File folder;~Cleanup(){folder.deleteRecursively();}} cleanup{temp};
    const auto sourceDir=temp.getChildFile("Source").getChildFile("Bass");check(sourceDir.createDirectory().wasOk(),"Create private fixture directory");
    const auto fixture=sourceDir.getChildFile("Example.briff"),bad=sourceDir.getChildFile("Bad.briff");check(fixture.replaceWithText(legacyText)&&bad.replaceWithText("<bad/>"),"Write isolated fixtures");
    const auto root=temp.getChildFile("Library");std::atomic<bool> cancel{false};
    const auto tuning=riff::parseTuning("4=28");auto imported=riff::importLibrary(root,temp.getChildFile("Source"),tuning,cancel);check(imported.imported==1&&imported.failed==1&&imported.entries.size()==1,"Folder import or corrupt-file diagnostic");
    check(imported.entries.front().riff.events.front().pitch==30&&imported.entries.front().folder.find("Bass")!=std::string::npos,"Folder hierarchy or profile lost");
    check(fixture.loadFileAsString()==legacyText&&bad.loadFileAsString()=="<bad/>","Source file changed");
    auto duplicate=riff::importLibrary(root,temp.getChildFile("Source"),tuning,cancel);check(duplicate.duplicates==1&&duplicate.imported==0&&duplicate.entries.size()==1,"Duplicate import");
    auto reopened=riff::loadLibrary(root,cancel);check(reopened.entries.size()==1&&reopened.entries.front().riff==imported.entries.front().riff,"Library reopen");
    reject([]{riff::parseTuning("4=28,4=40");});
    // Contextual tuning: only sounding, resolvable string/fret events with
    // missing pitches are requested. Exact MIDI/FX sources bypass the prompt.
    const auto exactSource=sourceDir.getChildFile("Exact.briff");
    check(exactSource.replaceWithText(R"(<Riff Ver="2.1" PPQBase="480" Time-Signature="4/4" Measures="1"><String ID="5"><Note Begin="1" End="20" NoteID="23" Fret="0" Velocity="64" Articulation="Sus"/></String></Riff>)"),"Write exact pitch fixture");
    const auto inferText=R"(<Riff Ver="2.1" PPQBase="480" Time-Signature="4/4" Measures="1"><String ID="3"><Note Begin="0" End="30" Fret="2" Velocity="64"/><Note Begin="40" End="50" NoteID="40" Fret="3" Velocity="64"/></String></Riff>)";
    const auto inferred=riff::importAmple(inferText,"Inferred");
    check(inferred.events.front().pitch==39&&riff::missingOpenStrings(inferred).empty(),"Consistent exact source pitches establish missing open-string reference");
    const auto contextualRoot=temp.getChildFile("Contextual");
    auto scan=riff::scanSourceTuning(contextualRoot,sourceDir,cancel);
    check(!contextualRoot.exists()&&scan.requests.size()==1&&scan.requests.front().file==fixture&&scan.requests.front().strings==riff::MissingOpenStrings{{4,2}},"Read-only scan prompts exactly missing string IDs; exact notes bypass");
    cancel.store(true);check(riff::scanSourceTuning(contextualRoot,sourceDir,cancel).cancelled&&!contextualRoot.exists(),"Cancelled preflight never modifies library");cancel.store(false);
    reject([&]{riff::validateMissingTuning(riff::parseTuning("4=126"),scan.requests.front().strings);});
    reject([&]{riff::validateMissingTuning(riff::parseTuning("3=28"),scan.requests.front().strings);});
    riff::validateMissingTuning(tuning,scan.requests.front().strings);
    riff::TuningAssignments assignments{{fixture,tuning}};
    auto contextual=riff::importLibrary(contextualRoot,sourceDir,{},cancel,&assignments);
    check(contextual.imported==2&&contextual.failed==1&&std::ranges::any_of(contextual.entries,[](const auto& entry){return entry.riff.name=="Exact"&&entry.riff.events.front().pitch==23&&entry.riff.profile.openStrings.empty();}),"Contextual import preserves exact extended pitch without target-range restriction");
    auto contextualRepeat=riff::importLibrary(contextualRoot,sourceDir,{},cancel,&assignments);
    check(contextualRepeat.duplicates==2&&contextualRepeat.imported==0&&contextualRepeat.entries.size()==2,"Same contextual tuning reimport deduplicates");
    const auto upgradeRoot=temp.getChildFile("Upgrade");
    check(riff::importLibrary(upgradeRoot,fixture,{},cancel).imported==1,"Older unresolved entry fixture");
    const auto upgrade=riff::importLibrary(upgradeRoot,fixture,{},cancel,&assignments);
    check(upgrade.imported==1&&upgrade.entries.size()==1&&upgrade.entries.front().riff.events.front().pitch==30,"Correct old unresolved pitch in place instead of adding duplicate");
    mrs::ArticulationMap map;map.name="Test target";map.rows.push_back({"pm","Palm Mute",0,33,83,2,true});map.rows.push_back({"sus","Sustain",0,12,100,-1,false});
    auto prep=riff::prepare(resolved,map,{},0);check(prep.playable()&&prep.midi.notes.front().pitch==30&&prep.midi.notes.front().length==120&&prep.midi.articulations.front().row=="pm"&&prep.midi.articulations.front().velocity==0,"Translate Palm Mute, preserve map velocity and source gate");
    check(!riff::prepare(legacy,map,{},0).playable(),"Unresolved pitch must stop playback");check(!riff::prepare(effect,map,{},0).playable(),"Unmapped effect must stop playback");
    map.rows.push_back({"slap","Slap Left",0,45,91,-1,true});auto fx=riff::prepare(effect,map,{},0);check(fx.playable()&&fx.midi.notes.empty()&&fx.midi.articulations.front().row=="slap","Unpitched effect maps only to articulation");
    map.rows.push_back({"second","Palm Mute",0,34,85,-1,true});check(!riff::prepare(resolved,map,{},0).playable(),"Ambiguous articulation must not guess");
    riff::Overrides overrides{{"palm-mute","second"}};riff::writeOverrides(temp.getChildFile("Mappings"),map,overrides);check(riff::readOverrides(temp.getChildFile("Mappings"),map)==overrides,"Manual matching persistence");check(riff::prepare(resolved,map,overrides,0).midi.articulations.front().row=="second","Manual row override");auto revised=map;revised.rows.back().pitch=35;check(riff::readOverrides(temp.getChildFile("Mappings"),revised).empty(),"Changed map must not inherit stale override");
    // Ample DN denotes Dead Note, not an unknown instruction. Keep the
    // original NoteID and map the technique through the actual instrument map.
    const auto deadText=R"(<Riff Ver="2.1" PPQBase="480" Time-Signature="4/4" Measures="1"><String ID="3"><Note Begin="0" End="60" NoteID="42" Fret="2" Velocity="64" Articulation="DN" Legato="No Legato"/></String></Riff>)";
    const auto dead=riff::importAmple(deadText,"Dead note");
    check(dead.events.front().articulation=="dead-note"&&dead.events.front().pitch==42&&dead.warnings.empty(),"Ample DN must be recognized");
    mrs::ArticulationMap deadMap;deadMap.name="Dead target";deadMap.rows.push_back({"dn","Dead Note",0,26,70,-1,false});
    const auto preparedDead=riff::prepare(dead,deadMap,{},0);
    check(preparedDead.playable()&&preparedDead.midi.notes.front().pitch==42&&preparedDead.midi.articulations.front().row=="dn","Dead Note should use target map without changing pitch or velocity");
    check(!riff::prepare(dead,std::nullopt,{},0).playable(),"Missing target technique must not silently flatten");
    auto oldDead=dead;oldDead.events.front().articulation="unmapped:DN";oldDead.warnings.push_back("Unmapped articulation or legato retained");
    check(riff::decode(riff::encode(oldDead))==dead,"Already imported Dead Notes upgrade in place");
    auto oldMixed=oldDead;auto unknown=oldMixed.events.front();unknown.articulation="unmapped:Other";unknown.source["Articulation"]="Other";oldMixed.events.push_back(unknown);
    auto mixed=riff::decode(riff::encode(oldMixed));check(mixed.events.front().articulation=="dead-note"&&!mixed.warnings.empty()&&!riff::prepare(mixed,deadMap,{},0).playable(),"Unknown technique still requires mapping");
    const auto dnSource=sourceDir.getChildFile("Dead note.briff");check(dnSource.replaceWithText(deadText),"Write DN fixture");auto dnRoot=temp.getChildFile("DeadLibrary");
    auto dnFolder=riff::safeFolder(dnRoot,sourceDir.getFileName());auto oldFile=dnFolder.getChildFile("Dead note.mrgroove");check(oldFile.replaceWithText(riff::string(riff::encode(oldDead))),"Write old DN library");
    auto dedup=riff::importLibrary(dnRoot,dnSource,{},cancel);check(dedup.duplicates==1&&dedup.imported==0&&dedup.entries.size()==1&&dedup.entries.front().riff==dead,"Updated importer must not duplicate existing DN library files");
    riff::writeOverrides(temp.getChildFile("Mappings"),deadMap,{{"unmapped:DN","dn"}});
    check(riff::readOverrides(temp.getChildFile("Mappings"),deadMap)==riff::Overrides{{"dead-note","dn"}},"Existing explicit DN mappings remain compatible");
    using Profile=riff::InstrumentProfile;
    check(riff::profilePitch(Profile::ampleBass,"palm-mute")==26&&riff::profilePitch(Profile::ampleMetal,"legato-slide")==25,"Verified vendor pitch mapping");
    mrs::ArticulationMap renamed{"Destination","",10,30,{{"pm","Arbitrary user name",0,26,83,2,true}}};
    auto profileDrop=riff::prepareProfile(resolved,Profile::ampleBass,renamed,0);check(profileDrop.playable()&&profileDrop.midi.notes.front().pitch==30&&profileDrop.midi.notes.front().velocity==72&&profileDrop.midi.articulations.front().row=="pm","Absolute pitch match regardless label and dedicated switch channel");
    auto mapless=riff::prepareProfile(resolved,Profile::ampleBass,{},0);
    check(mapless.midi.source_chords.size()==1&&mapless.midi.source_chords[0].symbol=="Cm7"&&
        !mapless.midi.notes.front().service&&mapless.midi.notes.back().service,"Source chords and service note identity survive prepared drop");check(mapless.playable()&&mapless.midi.notes.size()==3&&mapless.midi.notes.back().pitch==26&&mapless.midi.articulations.empty()&&!mapless.information.empty(),"Mapless transfer keeps pitched note");
    renamed.rows.push_back({"dup","Same switch",0,26,71,2,true});auto ambiguous=riff::prepareProfile(resolved,Profile::ampleBass,renamed,0);check(ambiguous.playable()&&ambiguous.midi.notes.size()==3&&ambiguous.midi.notes.back().pitch==26&&ambiguous.midi.articulations.empty()&&!ambiguous.information.empty(),"Ambiguous same-pitch rows fall back to note");
    renamed.rows.back().channel=-1;auto byChannel=riff::prepareProfile(resolved,Profile::ampleBass,renamed,0);check(byChannel.playable()&&byChannel.midi.articulations.front().row=="dup","Unique channel breaks duplicate pitch tie");
    auto partial=riff::prepareProfile(mixed,Profile::ampleBass,deadMap,0);check(partial.playable()&&partial.midi.notes.size()==2&&partial.midi.articulations.size()==1&&!partial.warnings.empty(),"Partial map retains all pitched events and recognizes only proven switch");
    auto audition=riff::prepareProfile(resolved,Profile::ampleBass,riff::profileMap(Profile::ampleBass),0,true);check(audition.playable()&&audition.midi.articulations.front().row=="ks26"&&audition.midi.notes.front().velocity==72,"Transient profile preview without project map");
    auto effectAudition=riff::prepareProfile(effect,Profile::ampleJ,riff::profileMap(Profile::ampleJ),0,true);check(effectAudition.playable()&&effectAudition.midi.notes.empty()&&effectAudition.midi.articulations.front().row=="ks92"&&effectAudition.midi.articulations.front().velocity==80,"Documented unpitched FX uses switch only and source velocity");
    auto noEffect=riff::prepareProfile(effect,Profile::ampleJ,{},0);check(noEffect.playable()&&std::ranges::any_of(noEffect.midi.notes,[](const auto& n){return n.pitch==92&&n.velocity==80;}),"Known FX without map retains exact keyswitch as MIDI note");
    const auto slide=riff::importAmple(R"(<Riff Ver="2.1" PPQBase="480" Time-Signature="4/4" Measures="1"><String ID="3"><Note Begin="0" End="60" NoteID="42" Fret="2" Velocity="64" Articulation="Sus" Legato="Slide Out"/></String></Riff>)","Isolated slide");
    const auto slidePrep=riff::prepareProfile(slide,Profile::ampleBass,riff::profileMap(Profile::ampleBass),0,true);
    check(slidePrep.playable()&&slidePrep.midi.notes.front().start==0&&slidePrep.midi.notes.front().length==120&&slidePrep.midi.articulations.front().row=="ks27"&&slidePrep.midi.articulations.front().start==60&&slidePrep.midi.articulations.front().length==60,"Documented Slide Out at note midpoint");
    auto slideIn=slide;slideIn.events.front().legato="slide-in";
    const auto inPrep=riff::prepareProfile(slideIn,Profile::ampleMetal,riff::profileMap(Profile::ampleMetal),0,true);
    check(inPrep.playable()&&inPrep.midi.articulations.front().row=="ks27"&&inPrep.midi.articulations.front().start==0,"Slide In uses onset and documented switch");
    // Isolated synthetic controls exercise root FX and explicit Leg markers,
    // a modern source curve and a discrete hold; the source metadata round-trips.
    const auto controlRiff=riff::importAmple(R"(<Riff Ver="2.1" PPQBase="480" Time-Signature="4/4" Measures="1"><String ID="3"><Note Begin="60" End="120" NoteID="42" Fret="2" Velocity="64" Articulation="SI"/></String><Note Begin="180" End="200" Articulation="Scratch 1" FX="1" Velocity="78"/><Note Begin="240" End="260" Leg="1" LegType="SO" Velocity="64"/><Note Begin="300" End="320" Articulation="Unknown FX" FX="1" Velocity="64"/><cc-1.Mod><p tick="0" value="10" curveType="stair"/><p tick="60" value="50" curveType="curve" curvePointTickProp="0.5" curvePointValueProp="0.4"/><p tick="120" value="70" curveType="stair"/></cc-1.Mod><cc-64.Hold><p tick="20" value="127" curveType="stair"/><p tick="80" value="0" curveType="stair"/></cc-64.Hold><cc-Bend><p tick="10" value="0" curveType="curve"/><p tick="40" value="64" curveType="stair"/><p tick="90" value="0" curveType="stair"/></cc-Bend></Riff>)","Controls");
    check(controlRiff.events.size()==4&&controlRiff.controls.size()==8&&riff::decode(riff::encode(controlRiff))==controlRiff,"Root FX, legato and source controller metadata round-trip");
    check(riff::role("SI")=="slide-in"&&riff::profilePitch(Profile::ampleJ,"slap")==31&&riff::profilePitch(Profile::ampleJ,"pop")==33&&riff::profilePitch(Profile::ampleJ,"tap")==32&&riff::profilePitch(Profile::ampleLegacyJP,"staccato")==30,"Documented bass keyswitches");
    const auto withControls=riff::prepareProfile(controlRiff,Profile::ampleJ,riff::profileMap(Profile::ampleJ),3,true);
    check(withControls.playable()&&withControls.midi.notes.size()==1&&withControls.midi.articulations.size()==3&&!withControls.warnings.empty(),"Unsupported root effect must not block playable notes");
    auto eventAt=[&](mrs::Tick at,int kind,int key,int value){return std::ranges::any_of(withControls.midi.events,[&](const auto& e){return e.start==at&&e.kind==kind&&e.channel==3&&e.data1==key&&e.data2==value;});};
    check(eventAt(0,2,1,10)&&eventAt(119,2,1,10)&&eventAt(120,2,1,50)&&eventAt(240,2,1,70),"Continuous CC endpoints and stair hold");
    check(eventAt(40,2,64,127)&&eventAt(160,2,64,0)&&eventAt(20,5,0,64)&&eventAt(180,5,0,64),"Hold and centered Bend events");
    const auto controlsDrop=riff::prepareProfile(controlRiff,Profile::ampleJ,{},3);
    check(controlsDrop.playable()&&controlsDrop.midi.notes.size()>=4&&controlsDrop.midi.events==withControls.midi.events,"Mapless import preserves the exact same controller schedule");
    check(riff::profilePitch(Profile::ampleJ,"repeat-note")==30&&!riff::profilePitch(Profile::ampleJ,"staccato")&&!riff::profilePitch(Profile::ampleJUnknown,"repeat-note")&&!riff::profilePitch(Profile::ampleJUnknown,"staccato"),"Repeat and Staccato version conflict");
    check(riff::profilePitch(Profile::ampleJF,"artificial-harmonic")==32&&!riff::profilePitch(Profile::ampleJF,"tap")&&!riff::profilePitch(Profile::ampleJFUnknown,"artificial-harmonic"),"JF Tap conflict");
    check(riff::profilePitch(Profile::ampleTR6,"pop")==30&&!riff::profilePitch(Profile::ampleTR6,"repeat-note")&&riff::profilePitch(Profile::ampleRay5,"legato-slide")==28&&riff::profilePitch(Profile::ampleRay5,"palm-mute")==26,"TR6 and modern metal variants");
    check(!riff::profilePitch(Profile::ampleMetalUnknown,"palm-mute")&&!riff::profilePitch(Profile::ampleMetalUnknown,"legato-slide")&&!riff::profilePitch(Profile::ampleMetalUnknown,"natural-harmonic")&&riff::profilePitch(Profile::ampleMetalUnknown,"slide-in")==27,"Unknown Metal version uses only non-conflicting slots");
    check(riff::role("PopX")=="dead-pop"&&riff::role("String Slap")=="string-slap"&&riff::role("SXT").starts_with("unmapped:")&&riff::profilePitch(Profile::ampleJ,"string-slap")==91&&!riff::profilePitch(Profile::ampleJUnknown,"string-slap"),"Only verified semantic aliases");
    check(!riff::hasNonlinearControlPoint({{"curvePointTickProp","0.5"},{"curvePointValueProp","0.5"}})&&riff::hasNonlinearControlPoint({{"curvePointTickProp","0.5"},{"curvePointValueProp","0.4"}}),"Collinear control point is not a custom curve warning");
    auto minorOnly=controlRiff;minorOnly.events.erase(minorOnly.events.begin()+1,minorOnly.events.end());minorOnly.events.front().articulation="sustain";
    const auto minorPrepared=riff::prepareProfile(minorOnly,Profile::ampleJ,riff::profileMap(Profile::ampleJ),3,true);
    const auto minorInspected=riff::inspectProfile(minorOnly,Profile::ampleJ);
    check(minorPrepared.playable()&&minorPrepared.warnings.empty()&&minorInspected.warnings.empty()&&minorPrepared.midi.events==withControls.midi.events&&std::ranges::any_of(minorPrepared.information,[](const auto& s){return s.starts_with("Pitch Bend source scale");}),"CC/Bend approximations are informative only and retain the same MIDI schedule");
    minorOnly.controls.push_back({"cc-invalid",20,{{"value","32"},{"curveType","stair"}}});
    check(!riff::inspectProfile(minorOnly,Profile::ampleJ).warnings.empty()&&!riff::prepareProfile(minorOnly,Profile::ampleJ,riff::profileMap(Profile::ampleJ),3,true).warnings.empty(),"Unsupported actual controller remains a warning");
    auto staleDiagnostics=controlRiff;staleDiagnostics.warnings={"Old diagnostic wording"};
    check(riff::equivalentSource(staleDiagnostics,controlRiff),"Derived warning changes do not duplicate source");
    staleDiagnostics.controls.front().source["value"]="20";
    check(!riff::equivalentSource(staleDiagnostics,controlRiff),"Different authored controller data is not a duplicate");
    check(riff::profilePitch(Profile::ampleUpright,riff::role("Hit Rim (Mute)"))==78&&riff::profilePitch(Profile::ampleAcoustic,riff::role("Hit Rim"))==82&&!riff::profilePitch(Profile::ampleJ,"fx-hit-rim-mute"),"Body effects differ between Acoustic, Upright and electric instruments");
    check(riff::profilePitch(Profile::ampleUpright,riff::role("Breath"))==90&&riff::profilePitch(Profile::ampleTR6,riff::role("Raking"))==90&&riff::profilePitch(Profile::ampleRay5,riff::role("FX Slide Turn 5"))==92&&!riff::profilePitch(Profile::ampleTR6,"fx-slide-down-4"),"Model-specific FX verified without conflicting TR6 command");
    const auto bodyFx=riff::importAmple(R"fx(<Riff Ver="2.1" PPQBase="480" Time-Signature="4/4" Measures="1"><Note Begin="30" End="60" Articulation="Hit Rim (Mute)" FX="1" Velocity="80"/></Riff>)fx","Upright body effect");
    const auto bodyPreview=riff::prepareProfile(bodyFx,Profile::ampleUpright,riff::profileMap(Profile::ampleUpright),0,true);
    check(bodyPreview.playable()&&bodyPreview.midi.notes.empty()&&std::ranges::any_of(bodyPreview.midi.articulations,[](const auto& a){return a.row=="ks78"&&a.velocity==80;}),"Unpitched Upright body hit through momentary command");
    const auto unverified=riff::prepareProfile(resolved,Profile::unverified,{},0,true);
    check(unverified.playable()&&unverified.midi.notes.size()==1&&unverified.midi.articulations.empty()&&!unverified.warnings.empty(),"Unverified instrument receives no guessed commands");
    const auto collision=riff::importAmple(R"(<Riff Ver="2.1" PPQBase="480" Time-Signature="4/4" Measures="1"><String ID="3"><Note Begin="60" End="120" NoteID="91" Fret="2" Velocity="64" Articulation="Sus"/></String><Note Begin="65" End="90" Articulation="String Slap" FX="1" Velocity="78"/></Riff>)","Collision");
    const auto collisionDrop=riff::prepareProfile(collision,Profile::ampleJ,{},0);
    check(collisionDrop.playable()&&std::ranges::count_if(collisionDrop.midi.notes,[](const auto& n){return n.pitch==91;})==1&&!collisionDrop.warnings.empty(),"Collision does not merge or replace musical pitch");
    const auto overlap=riff::importAmple(R"(<Riff Ver="2.1" PPQBase="480" Time-Signature="4/4" Measures="1"><String ID="3"><Note Begin="60" End="125" NoteID="42" Fret="2" Velocity="64" Articulation="Sus" Legato="Hammer-On/Pull-Off"/><Note Begin="120" End="180" NoteID="44" Fret="4" Velocity="80" Articulation="Sus"/></String></Riff>)","Overlap");
    const auto legPrepared=riff::prepareProfile(overlap,Profile::ampleJ,riff::profileMap(Profile::ampleJ),0,true);
    check(legPrepared.playable()&&legPrepared.midi.notes.size()==2&&legPrepared.midi.articulations.size()==1&&legPrepared.midi.articulations.front().row=="ks29"&&legPrepared.midi.articulations.front().length==240,"Preserve written overlapping gates and hold legato through second note");
    auto pair=overlap;
    pair.events.front().articulation="palm-mute";
    const auto both=riff::prepareProfile(pair,Profile::ampleJ,riff::profileMap(Profile::ampleJ),0,true);
    check(both.midi.notes.size()==2&&both.midi.articulations.size()==2&&both.midi.articulations[0].row=="ks26"&&both.midi.articulations[1].row=="ks29"&&both.midi.articulations[1].length==240,"PM with hammer needs both switches without extra music");
    check(riff::role("Hit Top(mute)")=="fx-hit-top-mute"&&riff::role("Hit Top(open)")=="fx-hit-top-open","Acoustic body aliases");
    check(riff::profilePitch(Profile::ampleAcoustic, riff::role("Hit Top(mute)"))==80&&!riff::profilePitch(Profile::ampleJ, riff::role("Hit Top(open)")),"Acoustic FX must not trigger J switches");
    for(const auto& [technique,key]:std::array<std::pair<const char*,const char*>,3>{{{"palm-mute","ks26"},{"slap","ks31"},{"pop","ks33"}}}){
        pair.events.front().articulation=technique;
        const auto target=riff::profileMap(Profile::ampleJ);
        const auto auditionPair=riff::prepareProfile(pair,Profile::ampleJ,target,0,true);
        const auto droppedPair=riff::prepareProfile(pair,Profile::ampleJ,target,0);
        const auto& switches=droppedPair.midi.articulations;
        // The drop materialises the preview's implicit Sustain before the first onset.
        check(switches.size()==3&&switches[0].row=="ks24"&&switches[0].start==0&&switches[1].row==key&&switches[2].row=="ks29"&&
              std::ranges::equal(std::span(switches).subspan(1),auditionPair.midi.articulations),"Compound switches match after drop");
    }
    const auto acousticPair=riff::prepareProfile(pair,Profile::ampleAcoustic,{},0,true);
    check(acousticPair.midi.articulations.size()==1&&acousticPair.midi.articulations.front().row=="ks29"&&!acousticPair.warnings.empty(),"Unsupported Pop keeps hammer without guessing a switch");
    auto gap=overlap;gap.events.front().end=gap.events[1].start-2;
    check(riff::inspectProfile(overlap,Profile::ampleJ).warnings.empty()&&!riff::inspectProfile(gap,Profile::ampleJ).warnings.empty(),"Legato gap is diagnosed before preview, genuine overlap is not");
    const auto gapPreview=riff::prepareProfile(gap,Profile::ampleJ,riff::profileMap(Profile::ampleJ),0,true);
    check(gapPreview.playable()&&std::ranges::any_of(gapPreview.warnings,[](const auto& warning){return warning.find("Legato needs")!=std::string::npos;}),"Gap remains playable with the same warning as badge inspector");
    for(int i=1;i<argc;++i){std::ifstream input(argv[i],std::ios::binary);check(input.good(),"Sample not readable");const std::string bytes{std::istreambuf_iterator<char>(input),{}};auto r=riff::importAmple(bytes,"Private sample");check(riff::decode(riff::encode(r))==r,"Private sample round-trip");for(auto profile:{Profile::ampleAcoustic,Profile::ampleJ}){
        auto destination=riff::profileMap(profile);
        const auto preview=riff::prepareProfile(r,profile,destination,0,true);
        const auto drop=riff::prepareProfile(r,profile,destination,0);
        check(preview.playable()&&drop.playable(),"Sample playback preparation");
        std::cout<<(profile==Profile::ampleJ?"ABJ":"ABA")<<" music="<<preview.midi.notes.size()<<" switches="<<preview.midi.articulations.size()<<" transferred="<<drop.midi.articulations.size();
        for(int p:{26,28,29,80,81,82,92,93}){
            const auto key="ks"+std::to_string(p);
            const auto count=std::ranges::count(preview.midi.articulations,key,&mrs::ArticulationEvent::row);
            check(count==std::ranges::count(drop.midi.articulations,key,&mrs::ArticulationEvent::row),"Preview/drop switch count mismatch");
            std::cout<<" "<<p<<"="<<count;
        }
        std::cout<<"\n";
    }
    std::cout<<"Private sample "<<i<<": "<<r.events.size()<<" events, "<<r.chords.size()<<" chord regions, "<<r.warnings.size()<<" warnings, round-trip PASS\n";}
    std::cout<<"Groove riff contracts PASS\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
