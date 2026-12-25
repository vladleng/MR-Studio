#include "MeterTrack.h"
#include "ChordTrack.h"
#include "Desktop.h"
#include "KeyTrack.h"
#include "TempoTrack.h"
#include "SectionTrack.h"
#include "MarkerTrack.h"
#include "MusicalLaneControls.h"
#include <algorithm>

namespace ui {
namespace {
juce::String label(const std::string& text) { return juce::String::fromUTF8(text.c_str()); }
juce::String position(const mrs::Timeline& timeline,mrs::Tick tick){
    const auto value=timeline.musical_position(tick);
    return juce::String(value.bar)+":"+juce::String(value.beat)+":"+juce::String(value.tick);
}
mrs::Tick parsePosition(const mrs::Timeline& timeline,const juce::String& text){
    const auto parts=juce::StringArray::fromTokens(text.trim(),":","");
    if(parts.size()!=3||std::any_of(parts.begin(),parts.end(),[](const auto& part){
        return part.isEmpty()||part.length()>14||!part.containsOnly("0123456789");
    }))throw std::invalid_argument("Enter the chord position as bar:beat:tick");
    const auto beat=parts[1].getLargeIntValue();
    if(beat<1||beat>64)throw std::invalid_argument("Enter a beat between 1 and 64");
    return timeline.to_ticks({parts[0].getLargeIntValue(),static_cast<int>(beat),parts[2].getLargeIntValue()});
}
class ChordSwatch final : public juce::TextButton {
    void paintButton(juce::Graphics& g,bool hovered,bool pressed) override {
        juce::TextButton::paintButton(g,hovered,pressed);
        const auto fill=findColour(buttonColourId);
        g.setColour(fill);g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(3.f),3.f);
        if(getToggleState()){
            g.setColour(onAccent(fill));g.setFont(Theme::browserFont());
            g.drawText(juce::String::fromUTF8("✓"),getLocalBounds(),juce::Justification::centred);
        }
    }
};

class ChordSelector final : public juce::AlertWindow {
public:
    ChordSelector(juce::Component* anchor,Theme& theme,juce::String symbol,juce::String start,juce::String end,
                  std::optional<std::uint32_t> color,bool source=false)
        : AlertWindow(source?"Source Chord Selector":"Chord Selector", "", NoIcon, anchor),selectedColour(color) {
        setLookAndFeel(&theme);
        configureStudioDialogPanel(*this);
        constexpr int width=464;
        fields.setSize(width,source?202:244);
        const auto addLabel=[&](std::size_t i,const char* caption,juce::Rectangle<int> rect){
            auto& heading=headings[i];fields.addAndMakeVisible(heading);
            configureStudioDialogLabel(heading,StudioDialogText::secondary);
            heading.setText(caption,juce::dontSendNotification);heading.setBounds(rect);
        };
        addLabel(0,"Root",{10,2,112,18});
        for(std::size_t i=0;i<roots.size();++i){
            auto& button=roots[i];
            const auto pitch=pitches[static_cast<int>(i)];
            fields.addAndMakeVisible(button);
            button.setButtonText(pitch);button.setTitle("Root "+pitch);button.setComponentID("chord-root-"+juce::String(static_cast<int>(i)));
            button.setBounds(10+static_cast<int>(i)*37,22,33,28);
            button.onClick=[this,i]{setRoot(static_cast<int>(i));updateSymbol();};
        }
        auto basses = pitches;
        basses.insert(0,"Root");
        const std::array<juce::StringArray,4> choices{{
            {"maj","m","dim","aug","sus2","sus4","6","m6","7","maj7","m7","mMaj7","m7b5","dim7"},
            {"None","b9","9","#9","11","#11","b13","13"},{"Default","b5","#5"},basses}};
        const std::array<const char*,4> keys{"quality","extension","fifth","bass"};
        const std::array<const char*,4> titles{"Quality","Extension","Altered fifth","Bass"};
        for(std::size_t i=0;i<boxes.size();++i){
            const auto x=10+static_cast<int>(i)*112;
            addLabel(i+1,titles[i],{x,55,104,18});
            auto& box=boxes[i];fields.addAndMakeVisible(box);box.setTitle(titles[i]);box.setComponentID(keys[i]);
            box.addItemList(choices[i],1);box.setSelectedItemIndex(0,juce::dontSendNotification);
            box.setBounds(x,75,104,28);
            box.onChange=[this]{updateSymbol();};
        }
        const std::array<juce::String,3> values{std::move(symbol),std::move(start),std::move(end)};
        const std::array<const char*,3> inputKeys{"symbol","start","end"};
        const std::array<const char*,3> inputTitles{"Chord symbol","Start","End (exclusive)"};
        const std::array<int,3> xs{10,230,342};
        const std::array<int,3> widths{210,102,102};
        for(std::size_t i=0;i<inputs.size();++i){
            addLabel(i+5,inputTitles[i],{xs[i],109,widths[i],18});
            auto& input=inputs[i];fields.addAndMakeVisible(input);
            input.setTitle(inputTitles[i]);input.setComponentID(inputKeys[i]);
            input.setFont(theme.font(13));input.setText(values[i],false);input.setSelectAllWhenFocused(true);
            input.onReturnKey=[this]{triggerButtonClick("Save");};
            input.onEscapeKey=[this]{triggerButtonClick("Cancel");};
            input.setBounds(xs[i],129,widths[i],28);
            if(i>0)input.setTooltip("Bar:beat:tick");
        }
        fields.addAndMakeVisible(preview);preview.setBounds(10,166,260,28);
        fields.addAndMakeVisible(midi);midi.setBounds(278,166,166,28);
        midi.setTooltip("Hold keys on the selected instrument's MIDI input. Uses the selected root if held, otherwise the lowest note.");
        addLabel(8,"Color",{10,207,40,26});
        fields.addAndMakeVisible(automaticColour);automaticColour.setBounds(50,207,65,26);
        automaticColour.onClick=[this]{selectedColour.reset();refreshColors();};
        for(std::size_t i=0;i<swatches.size();++i){
            const auto& spec=ObjectPalette::tags[i];
            auto& swatch=swatches[i];fields.addAndMakeVisible(swatch);
            swatch.setTitle(spec.name);swatch.setTooltip(spec.name);swatch.setComponentID("chord-color-"+juce::String(static_cast<int>(i)));
            const auto fill=juce::Colour(0xff000000|spec.rgb);
            swatch.setColour(juce::TextButton::buttonColourId,fill);
            swatch.setColour(juce::TextButton::buttonOnColourId,fill);
            swatch.setColour(juce::TextButton::textColourOnId,onAccent(fill));
            swatch.setBounds(122+static_cast<int>(i)*32,207,26,26);
            swatch.onClick=[this,rgb=spec.rgb]{selectedColour=rgb;refreshColors();};
        }
        if(source){headings[8].setVisible(false);automaticColour.setVisible(false);for(auto& swatch:swatches)swatch.setVisible(false);}
        setRoot(0);refreshColors();addCustomComponent(&fields);
        addButton("Save",1,juce::KeyPress(juce::KeyPress::returnKey));
        addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
        configureStudioDialogPrimary(*getButton(0));
    }

    ~ChordSelector() override {
        removeCustomComponent(0);
        setLookAndFeel(nullptr);
    }

    juce::TextButton preview {"Preview chord"};
    juce::TextButton midi {"Use held MIDI notes"};

    std::optional<mrs::ChordHarmony> harmony() const {
        const auto symbol = inputs[0].getText();
        return captured && symbol == capturedSymbol ? captured : mrs::parse_chord_harmony(symbol.toStdString());
    }

    void capture(const std::bitset<128>& held) {
        if (held.none()) throw std::invalid_argument("Hold notes on the selected instrument's MIDI input");
        mrs::ChordHarmony result;
        const auto chosenRoot = rootChoice;
        int lowest = 0;
        while (!held.test(static_cast<std::size_t>(lowest))) ++lowest;
        result.root = lowest % 12;
        for (int n = lowest; n < 128; ++n)
            if (held.test(static_cast<std::size_t>(n)) && n % 12 == chosenRoot)
                result.root = chosenRoot;
        if (result.root != lowest % 12) result.bass = lowest % 12;
        juce::StringArray notes;
        for (int n = lowest; n < 128; ++n)
            if (held.test(static_cast<std::size_t>(n))) {
                const auto pitch = n % 12;
                result.intervals |= 1u << ((pitch - result.root + 12) % 12);
                notes.addIfNotAlreadyThere(pitches[pitch]);
            }
        capturedSymbol = pitches[result.root] + " [" + notes.joinIntoString(" ") + "]";
        inputs[0].setText(capturedSymbol, false);
        captured = result;
        syncFromSymbol();
    }

    void bindSymbol(std::optional<mrs::ChordHarmony> stored) {
        auto* editor = &inputs[0];
        editor->onTextChange = [this] { syncFromSymbol(); };
        captured = stored;
        capturedSymbol = editor->getText();
        syncFromSymbol();
    }
    juce::String symbol() const { return inputs[0].getText(); }
    juce::String start() const { return inputs[1].getText(); }
    juce::String end() const { return inputs[2].getText(); }
    std::optional<std::uint32_t> colour() const { return selectedColour; }

private:
    void syncFromSymbol(){
        if (const auto harmony = this->harmony()) {
            setRoot(harmony->root);
            getComboBoxComponent("bass")->setSelectedItemIndex(
                harmony->bass ? *harmony->bass + 1 : 0, juce::dontSendNotification);
            for (const auto* name : {"quality","extension","fifth"})
                getComboBoxComponent(name)->setSelectedItemIndex(0, juce::dontSendNotification);
            selectQuality(*harmony);
        }
        updateNotes();
    }
    juce::Component fields;
    std::array<juce::Label,9> headings;
    std::array<juce::TextButton,12> roots;
    std::array<juce::ComboBox,4> boxes;
    std::array<juce::TextEditor,3> inputs;
    juce::TextButton automaticColour{"Auto"};
    std::array<ChordSwatch,ObjectPalette::tags.size()> swatches;
    std::optional<std::uint32_t> selectedColour;
    int rootChoice{};
    const juce::StringArray pitches {"C","C#","D","Eb","E","F","F#","G","Ab","A","Bb","B"};
    std::optional<mrs::ChordHarmony> captured;
    juce::String capturedSymbol;

    juce::ComboBox* getComboBoxComponent(const juce::String& key){
        if(key=="quality")return &boxes[0];
        if(key=="extension")return &boxes[1];
        if(key=="fifth")return &boxes[2];
        return &boxes[3];
    }
    void setRoot(int value){
        rootChoice=value;
        for(std::size_t i=0;i<roots.size();++i)
            roots[i].setToggleState(static_cast<int>(i)==value,juce::dontSendNotification);
    }
    void refreshColors(){
        automaticColour.setToggleState(!selectedColour,juce::dontSendNotification);
        for(std::size_t i=0;i<swatches.size();++i){
            const bool active=selectedColour==ObjectPalette::tags[i].rgb;
            swatches[i].setToggleState(active,juce::dontSendNotification);
        }
    }
    void selectQuality(const mrs::ChordHarmony& harmony) {
        auto* quality = getComboBoxComponent("quality");
        auto* extension = getComboBoxComponent("extension");
        auto* fifth = getComboBoxComponent("fifth");
        for (int q = 0; q < quality->getNumItems(); ++q)
            for (int e = 0; e < extension->getNumItems(); ++e)
                for (int f = 0; f < fifth->getNumItems(); ++f) {
                    if (mrs::parse_chord_harmony(makeSymbol(harmony.root,q,e,f,
                            harmony.bass ? *harmony.bass + 1 : 0).toStdString()) != harmony) continue;
                    quality->setSelectedItemIndex(q, juce::dontSendNotification);
                    extension->setSelectedItemIndex(e, juce::dontSendNotification);
                    fifth->setSelectedItemIndex(f, juce::dontSendNotification);
                    return;
                }
    }

    juce::String makeSymbol(int root, int quality, int extension, int fifth, int bass) {
        auto symbol = pitches[std::max(0,root)];
        if (quality > 0) symbol += getComboBoxComponent("quality")->getItemText(quality);
        juce::StringArray alterations;
        if (extension > 0) alterations.add(getComboBoxComponent("extension")->getItemText(extension));
        if (fifth > 0) alterations.add(getComboBoxComponent("fifth")->getItemText(fifth));
        if (!alterations.isEmpty()) symbol += "(" + alterations.joinIntoString(",") + ")";
        if (bass > 0) symbol += "/" + pitches[bass-1];
        return symbol;
    }

    void updateSymbol() {
        const auto choice = [this](const char* key) {return getComboBoxComponent(key)->getSelectedItemIndex();};
        captured.reset();
        inputs[0].setText(makeSymbol(rootChoice,choice("quality"),choice("extension"),
                                    choice("fifth"),choice("bass")), false);
        updateNotes();
    }

    void updateNotes() {
        const auto harmony = this->harmony();
        juce::StringArray notes;
        if (harmony) {
            for (unsigned i = 0; i < 24; ++i)
                if (harmony->intervals & (1u << i))
                    notes.add(pitches[(harmony->root + static_cast<int>(i)) % 12]);
            if (harmony->bass) notes.add("Bass " + pitches[*harmony->bass]);
        }
        preview.setEnabled(harmony.has_value());
        preview.setButtonText(harmony ? "Preview  " + notes.joinIntoString("  ") : "No harmonic tones");
    }
};
}
void showRiffSourceChordSelector(Desktop& owner,juce::Component& anchor,const std::string& symbol,
    const std::optional<mrs::ChordHarmony>& harmony,mrs::Tick start,mrs::Tick end,
    std::function<void(std::string,std::optional<mrs::ChordHarmony>,mrs::Tick,mrs::Tick)> done){
    const auto project=owner.project();
    const mrs::Timeline time(project->time,project->sample_rate);
    auto* alert=new ChordSelector(&anchor,owner.theme,label(symbol),position(time,start),position(time,end),std::nullopt,true);
    alert->bindSymbol(harmony);
    const auto store=owner.app.services().projects;
    juce::Component::SafePointer<Desktop> safeOwner(&owner);
    juce::Component::SafePointer<juce::Component> safeAnchor(&anchor);
    alert->midi.onClick=[safeOwner,safeAnchor,alert,store]{
        if(!safeOwner||!safeAnchor||store!=safeOwner->app.services().projects)return;
        safeOwner->run([&]{if(!safeOwner->selectedTrack)throw std::invalid_argument("Select an instrument track");
            alert->capture(safeOwner->app.held_chord_notes(*safeOwner->selectedTrack));});
    };
    alert->preview.onClick=[safeOwner,safeAnchor,alert,store]{
        if(!safeOwner||!safeAnchor||store!=safeOwner->app.services().projects)return;
        safeOwner->run([&]{
            const auto h=alert->harmony();if(!h||!safeOwner->selectedTrack)return;
            const auto id=*safeOwner->selectedTrack;
            std::vector<int> notes;
            if(h->bass)notes.push_back(48+*h->bass);
            for(unsigned i=0;i<24;++i)if(h->intervals&(1u<<i))notes.push_back(60+h->root+static_cast<int>(i));
            juce::Component::SafePointer<juce::TextButton> button(&alert->preview);
            button->setEnabled(false);
            std::erase_if(notes,[&](int note){return !safeOwner->app.audition_note(id,note,82);});
            juce::Timer::callAfterDelay(420,[safeOwner,button,store,id,notes]{
                if(safeOwner&&store==safeOwner->app.services().projects)
                    for(int note:notes)safeOwner->app.audition_note(id,note,82,0,false);
                if(button)button->setEnabled(true);
            });
        });
    };
    alert->enterModalState(true,juce::ModalCallbackFunction::create([safeOwner,safeAnchor,alert,store,timeMap=project->time,done=std::move(done)](int result){
        if(!safeOwner||!safeAnchor||result!=1)return;
        safeOwner->run([&]{
            if(store!=safeOwner->app.services().projects)throw std::runtime_error("Project changed; reopen Source Chord Selector");
            const auto p=safeOwner->project();
            if(p->time.meters!=timeMap.meters)throw std::runtime_error("Meter map changed; reopen Source Chord Selector");
            const mrs::Timeline timeline(p->time,p->sample_rate);
            const auto h=alert->harmony();if(!h)throw std::invalid_argument("Select a valid source chord");
            done(alert->symbol().toStdString(),h,parsePosition(timeline,alert->start()),parsePosition(timeline,alert->end()));
        });
    }),true);
}
ChordTrack::ChordTrack(Desktop& d, Arrangement& a) : owner(d), arrangement(a) {
    setWantsKeyboardFocus(true); setTitle("Chord Track");
    setDescription("Double click empty space to create; double click a chord to edit. Alt-drag to copy; Backspace to remove.");
    addAndMakeVisible(add);
    addAndMakeVisible(list);list.setTitle("Chords");list.setComponentID("chord-navigation");
    list.onChange=[this]{
        const auto index=list.getSelectedId()-1;
        restoreMusicalLaneCaption(list);
        if(index<0||index>=static_cast<int>(listed.size()))return;
        const auto item=listed[static_cast<std::size_t>(index)];
        owner.run([&]{
            if(owner.busyGesture()||owner.app.recording())throw std::runtime_error("Finish editing or recording before navigating");
            const auto project=owner.project();
            if(std::find(project->chords.begin(),project->chords.end(),item)==project->chords.end())return;
            owner.app.seek(mrs::Timeline(project->time,project->sample_rate).to_samples(item.start));
            selectGroup({item.id});
            arrangement.markers->clearSelection();arrangement.keys->clearSelection();arrangement.meters->clearSelection();
            arrangement.tempos->clearSelection();arrangement.sections->clearSelection();
            owner.selectedClip.reset();owner.selectedClips.clear();grabKeyboardFocus();
        });
    };
    add.setTooltip("Add a chord at the playhead or the next free position");
    add.onClick=[this] {
        owner.run([&] {
            const auto p=owner.project();
            const mrs::Timeline time(p->time,p->sample_rate);
            auto tick=time.to_ticks(owner.displayState().sample);
            for(const auto& c:p->chords) if(c.start<=tick&&tick<c.end) tick=c.end;
            edit({},tick);
        });
    };
}
void ChordTrack::resized() { layoutMusicalLaneControls(list,add,getHeight()); }
void ChordTrack::cancel() {
    const bool box=group.selecting;group.cancel();if(box)selected=group.primary();original.reset(); preview.reset(); gestureStore.reset(); copyDrag=false;
    setMouseCursor(juce::MouseCursor::NormalCursor); repaint();
}
void ChordTrack::sync(bool replaced) {
    add.setEnabled(!owner.app.recording());
    if(replaced){cancel();group.ids.clear();selected.reset();}
    const auto p=owner.project();group.sync(p->chords);
    if(replaced||listed!=p->chords||listedMeters!=p->time.meters){
        list.hidePopup();
        listed=p->chords;listedMeters=p->time.meters;list.clear(juce::dontSendNotification);
        const mrs::Timeline timeline(p->time,p->sample_rate);int id=0;
        for(const auto& item:listed){
            const auto pos=timeline.musical_position(item.start);
            list.addItem(label(item.symbol)+"  @ "+juce::String(pos.bar)+":"+juce::String(pos.beat),++id);
        }
        restoreMusicalLaneCaption(list);
    }
    if(selected&&std::none_of(p->chords.begin(),p->chords.end(),[&](const auto& c){return c.id==*selected;})) selected.reset();
    if(original&&(gestureStore!=owner.app.services().projects||p->time!=gestureTime||
       arrangement.pixelsPerSecond!=gestureZoom||arrangement.horizontal!=gestureScroll||
       std::none_of(p->chords.begin(),p->chords.end(),[&](const auto& c){return c==*original;}))) cancel();
    repaint();
}
juce::Rectangle<float> ChordTrack::chordRect(const mrs::Chord& c) const {
    const auto p=owner.project(); const mrs::Timeline time(p->time,p->sample_rate);
    const auto x=[&](mrs::Tick t){return static_cast<float>(Arrangement::left+
        static_cast<double>(time.to_samples(t))/p->sample_rate*arrangement.pixelsPerSecond-arrangement.horizontal);};
    const auto start=x(c.start);
    return {start,1.f,std::max(1.f,x(c.end)-start),22.f};
}
mrs::Tick ChordTrack::tickAt(float x,bool snapped) const {
    const auto p=owner.project(); const mrs::Timeline time(p->time,p->sample_rate);
    const auto sample=std::clamp((x-Arrangement::left+arrangement.horizontal)/
        arrangement.pixelsPerSecond*p->sample_rate,0.,static_cast<double>(mrs::max_sample));
    auto tick=time.to_ticks(static_cast<mrs::Sample>(std::llround(sample)));
    if(owner.snap&&snapped) tick=arrangement.snapTick(tick);
    return std::clamp(tick,mrs::Tick{0},mrs::max_tick);
}
std::optional<mrs::Chord> ChordTrack::chordAt(juce::Point<float> point) const {
    if(point.x<Arrangement::left) return {};
    for(const auto& c:owner.project()->chords) if(chordRect(c).contains(point)) return c;
    return {};
}
std::optional<mrs::Id> ChordTrack::currentChord() const {
    // Use the acknowledged shared context, including its half-open/gap semantics.
    const auto& context=owner.displayedMusical;
    if(context.current_chord&&context.project==owner.project()) return context.current_chord->id;
    return {};
}
int ChordTrack::edgeAt(const mrs::Chord& c,float x) const {
    const auto r=chordRect(c); const auto a=x-r.getX(),b=r.getRight()-x;
    return std::min(a,b)<std::min(6.f,r.getWidth()/3.f)?(a<=b?-1:1):0;
}
void ChordTrack::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(arrangementCanvas));
    g.setColour(juce::Colour(surface));g.fillRect(0,0,Arrangement::left,getHeight());
    g.setFont(Theme::browserFont());
    g.setColour(juce::Colour(primaryText));
    g.drawText("Chord Track",8,0,68,getHeight(),juce::Justification::centredLeft);
    g.saveState();g.reduceClipRegion(Arrangement::left,0,std::max(0,getWidth()-Arrangement::left),getHeight());
    arrangement.paintGrid(g,0,static_cast<float>(getHeight()));
    const auto current=currentChord();
    const auto draw=[&](const mrs::Chord& c,bool ghost){auto r=chordRect(c);const bool active=current==c.id,chosen=group.ids.contains(c.id.value);const auto color=juce::Colour(0xff000000|c.color.value_or(active?(owner.selectionColour().getARGB()&0xFFFFFF):0x414c58));g.setColour(color.withAlpha(ghost?.35f:clipFillAlpha));g.fillRoundedRectangle(r.reduced(.5f),3.f);g.setColour(ghost?(group.valid?juce::Colours::white:juce::Colours::salmon):chosen?(owner.assetSkin()?owner.selectionColour():juce::Colours::white):juce::Colour(0xff758494));g.drawRoundedRectangle(r.reduced(.375f),3.f,chosen||ghost?.75f:.5f);g.setColour(owner.assetSkin()?ObjectPalette::ink(color.getARGB()&0xFFFFFF,ghost?.35f:clipFillAlpha,arrangementCanvas):juce::Colours::whitesmoke);g.drawText(label(c.symbol),r.toNearestInt().reduced(5,0),juce::Justification::centredLeft,true);};
    for(const auto& stored:owner.project()->chords){auto c=stored;if(!copyDrag&&original){const auto at=std::find_if(group.previews.begin(),group.previews.end(),[&](const auto& item){return item.id==c.id;});if(at!=group.previews.end())c=*at;}draw(c,false);}
    if(copyDrag&&original)for(const auto& c:group.previews)draw(c,true);group.paintBox(g,owner.selectionColour());
    g.restoreState();
}
void ChordTrack::create(mrs::Tick start) {
    cancel();
    const auto p=owner.project();auto end=start+std::min(4*mrs::ppq,mrs::max_tick-start);
    for(const auto& c:p->chords)if(c.start>start){end=std::min(end,c.start);break;}
    selectGroup({owner.app.add_chord("Am",start,end)});
    arrangement.markers->clearSelection();arrangement.keys->clearSelection();arrangement.meters->clearSelection();arrangement.tempos->clearSelection();arrangement.sections->clearSelection();
    owner.selectedClip.reset();owner.selectedClips.clear();
}
void ChordTrack::selectGroup(const std::vector<mrs::Id>& ids){group.set(ids);selected=group.primary();}
void ChordTrack::duplicateSelected(){const auto values=group.selected(owner.project()->chords);if(values.empty())return;selectGroup(owner.app.transform_chords(values,groupEnd(values)-groupStart(values),true));}
void ChordTrack::removeSelected(){const auto values=group.selected(owner.project()->chords);if(values.empty())return;owner.app.remove_chords(values);clearSelection();}
void ChordTrack::splitSelected(mrs::Tick tick){owner.app.split_chords(group.selected(owner.project()->chords),tick);}
void ChordTrack::edit(std::optional<mrs::Chord> expected,mrs::Tick start) {
    if(owner.app.recording())throw std::invalid_argument("End recording before editing chords");
    cancel();
    arrangement.markers->clearSelection();arrangement.keys->clearSelection();arrangement.meters->clearSelection();arrangement.tempos->clearSelection();arrangement.sections->clearSelection();
    const auto p=owner.project();auto end=std::min(mrs::max_tick,start+4*mrs::ppq);
    if(!expected)for(const auto& c:p->chords)if(c.start>start){end=std::min(end,c.start);break;}
    const mrs::Timeline timeline(p->time,p->sample_rate);
    auto* alert=new ChordSelector(&owner,owner.theme,expected?label(expected->symbol):"Am",
        position(timeline,expected?expected->start:start),position(timeline,expected?expected->end:end),
        expected?expected->color:std::nullopt);
    alert->bindSymbol(expected ? expected->harmony : std::nullopt);
    juce::Component::SafePointer<ChordTrack> safe(this);
    const auto store=owner.app.services().projects;
    alert->midi.onClick = [safe,alert,store] {
        if (!safe || store != safe->owner.app.services().projects) return;
        safe->owner.run([&] {
            if (!safe->owner.selectedTrack)
                throw std::invalid_argument("Select an instrument track with a MIDI input");
            alert->capture(safe->owner.app.held_chord_notes(*safe->owner.selectedTrack));
        });
    };
    alert->preview.onClick = [safe,alert,store] {
        if (!safe || store != safe->owner.app.services().projects) return;
        safe->owner.run([&] {
            const auto harmony = alert->harmony();
            if (!harmony) return;
            const auto project = safe->owner.project();
            const auto selected = safe->owner.selectedTrack;
            const auto usable = [&](const auto& track) {
                return track.kind == mrs::TrackKind::instrument && !project->freeze_for(track.id);
            };
            const auto& tracks = project->tracks;
            auto track = std::find_if(tracks.begin(),tracks.end(),[&](const auto& t) {
                return selected && t.id == *selected && usable(t);
            });
            if (track == tracks.end()) track = std::find_if(tracks.begin(),tracks.end(),usable);
            if (track == tracks.end()) throw std::invalid_argument("Add an instrument track for chord preview");
            std::vector<int> notes;
            if (harmony->bass) notes.push_back(48 + *harmony->bass);
            for (unsigned i = 0; i < 24; ++i)
                if (harmony->intervals & (1u << i)) notes.push_back(60 + harmony->root + static_cast<int>(i));
            const auto id = track->id;
            auto* button = &alert->preview;
            juce::Component::SafePointer<juce::TextButton> preview(button);
            button->setEnabled(false);
            std::erase_if(notes,[&](int note) {return !safe->owner.app.audition_note(id,note,82);});
            juce::Timer::callAfterDelay(420,[safe,preview,store,id,notes] {
                if (safe && store == safe->owner.app.services().projects)
                    for (int note : notes) safe->owner.app.audition_note(id,note,82,0,false);
                if (preview) preview->setEnabled(true);
            });
        });
    };
    alert->enterModalState(true,juce::ModalCallbackFunction::create([safe,alert,store,expected,time=p->time](int result){
        if(!safe||result!=1)return;
        safe->owner.run([&] {
            if(store!=safe->owner.app.services().projects)throw std::runtime_error("Project changed; reopen the chord editor");
            const auto project=safe->owner.project();
            if(project->time.meters!=time.meters)throw std::runtime_error("Meter map changed; reopen the chord editor");
            const auto text=alert->symbol();
            if(text.trim().isEmpty())throw std::invalid_argument("Enter a chord symbol");
            const mrs::Timeline timeline(project->time,project->sample_rate);
            const auto begin=parsePosition(timeline,alert->start()),finish=parsePosition(timeline,alert->end());
            const auto symbol=text.toStdString();
            if(expected){auto value=*expected;value.symbol=symbol;value.start=begin;value.end=finish;
                value.harmony=alert->harmony();value.color=alert->colour();
                safe->owner.app.update_chord(*expected,value);safe->selectGroup({value.id});}
            else safe->selectGroup({safe->owner.app.add_chord(symbol,begin,finish,alert->harmony(),alert->colour())});
        });
    }),true);
}
void ChordTrack::menu(juce::Point<float> point) {
    arrangement.markers->clearSelection();arrangement.keys->clearSelection();arrangement.meters->clearSelection();arrangement.tempos->clearSelection();arrangement.sections->clearSelection();
    const auto expected=chordAt(point);selected=expected?std::optional<mrs::Id>{expected->id}:std::nullopt;
    if(!expected||!group.ids.contains(expected->id.value))group.set(expected?std::vector<mrs::Id>{expected->id}:std::vector<mrs::Id>{});
    const auto values=group.selected(owner.project()->chords);
    owner.selectedClip.reset();owner.selectedClips.clear();owner.refresh();
    juce::PopupMenu m;m.setLookAndFeel(&owner.theme);
    const bool enabled=!owner.app.recording();
    m.addItem(1,expected?"Edit chord...":"Add chord...",enabled&&values.size()<=1);
    if(expected){m.addItem(3,"Duplicate (D)",enabled);m.addItem(2,"Remove selected chords (Backspace)",enabled);m.addItem(4,"Split selected chords",enabled);m.addItem(5,"Default color",enabled);}
    auto color=std::make_shared<std::uint32_t>(expected?expected->color.value_or(0x414c58):0x414c58);
    if(expected){m.addSeparator();auto palette=std::make_unique<MenuColourPalette>(owner.theme,*color,color,false,true);palette->setEnabled(enabled);paletteEditor=palette.get();m.addCustomItem(10,std::move(palette),nullptr,"Chord color");}
    juce::Component::SafePointer<ChordTrack> safe(this);const auto store=owner.app.services().projects;
    const auto tick=tickAt(point.x);
    m.showMenuAsync(studioPopupOptions(this,localPointToGlobal(point.roundToInt())),[safe,store,expected,tick,color,values](int result){
        if(!safe||!result)return;
        safe->owner.run([&] {
            if(store!=safe->owner.app.services().projects)throw std::runtime_error("Project changed; reopen the menu");
            if(values!=safe->group.selected(safe->owner.project()->chords))throw std::runtime_error("Selection changed; reopen the menu");
            if((result==10||result==5)&&expected)safe->owner.app.set_chord_colors(values,result==5?std::nullopt:std::optional<std::uint32_t>{*color});
            else if(result==1&&values.size()<=1)safe->edit(expected,tick);
            else if(result==2&&expected)safe->removeSelected();
            else if(result==3&&expected)safe->duplicateSelected();
            else if(result==4&&expected)safe->splitSelected(tick);
        });
    });repaint();
}
void ChordTrack::mouseDown(const juce::MouseEvent& e){
    cancel();grabKeyboardFocus();arrangement.markers->clearSelection();arrangement.keys->clearSelection();arrangement.meters->clearSelection();arrangement.tempos->clearSelection();arrangement.sections->clearSelection();owner.selectedClip.reset();owner.selectedClips.clear();
    if(e.mods.isPopupMenu()){menu(e.position);return;}if(!e.mods.isLeftButtonDown()||e.x<Arrangement::left)return;const auto c=chordAt(e.position);
    if(!c){group.beginBox(e.position,e.mods.isShiftDown());selected=group.primary();repaint();return;}
    if(owner.knifeMode){selectGroup({c->id});owner.run([&]{splitSelected(tickAt(e.position.x));});return;}
    if(e.mods.isShiftDown()){group.toggle(c->id);selected=group.primary();owner.refresh();repaint();return;}
    if(!group.ids.contains(c->id.value))selectGroup({c->id});else selected=c->id;
    if(!owner.app.recording()){original=c;preview=c;group.originals=group.selected(owner.project()->chords);group.previews=group.originals;gestureStore=owner.app.services().projects;gestureTime=owner.project()->time;gestureZoom=arrangement.pixelsPerSecond;gestureScroll=arrangement.horizontal;dragX=e.position.x;anchor=tickAt(dragX,false);copyDrag=e.mods.isAltDown();edge=copyDrag||group.ids.size()>1?0:edgeAt(*c,dragX);}
    owner.refresh();repaint();
}
void ChordTrack::mouseDrag(const juce::MouseEvent& e){
    if(group.selecting){group.boxDrag(e.position,owner.project()->chords,[&](const auto& c){return chordRect(c);},getLocalBounds().toFloat().withTrimmedLeft(Arrangement::left));selected=group.primary();repaint();return;}
    if(!original)return;if(owner.app.recording()||gestureStore!=owner.app.services().projects||owner.project()->time!=gestureTime||arrangement.pixelsPerSecond!=gestureZoom||arrangement.horizontal!=gestureScroll){cancel();return;}
    const auto& lane=owner.project()->chords;const auto raw=tickAt(e.position.x,false)-anchor;
    group.previews=group.originals;
    if(!edge){const auto delta=groupDelta(group.originals,*original,raw,owner.snap,lane,copyDrag,[&](mrs::Tick tick){return chordRect({{},"",tick,tick+1}).getX();},[&](mrs::Tick tick){return arrangement.snapTick(tick);});for(auto& c:group.previews){c.start+=delta;c.end+=delta;}}
    else{auto& c=group.previews.front();mrs::Tick low=0,high=mrs::max_tick;for(const auto& other:lane)if(other.id!=c.id){if(other.end<=c.start)low=std::max(low,other.end);if(other.start>=c.end)high=std::min(high,other.start);}const auto snap=[&](mrs::Tick tick){return owner.snap?arrangement.snapTick(tick):tick;};if(edge<0)c.start=std::clamp(snap(c.start+raw),low,c.end-1);else c.end=std::clamp(snap(c.end+raw),c.start+1,high);}
    group.valid=groupValid(group.previews,lane,group.ids,copyDrag);preview=*std::find_if(group.previews.begin(),group.previews.end(),[&](const auto& c){return c.id==original->id;});repaint();
}
void ChordTrack::mouseUp(const juce::MouseEvent& e){
    if(group.selecting){group.endBox();selected=group.primary();owner.refresh();repaint();return;}if(!original)return;
    if(owner.project()->time!=gestureTime||arrangement.pixelsPerSecond!=gestureZoom||arrangement.horizontal!=gestureScroll){cancel();return;}
    const auto expected=group.originals,values=group.previews;const auto store=gestureStore;const bool copying=copyDrag,valid=group.valid;const auto resize=edge;const bool moved=std::abs(e.position.x-dragX)>=2;cancel();
    if(!moved||values==expected)return;if(!valid){owner.message="Chords overlap; choose a free position";owner.repaint();return;}
    owner.run([&]{if(store!=owner.app.services().projects)throw std::runtime_error("Project changed; retry chord gesture");if(resize)owner.app.update_chord(expected.front(),values.front());else selectGroup(owner.app.transform_chords(expected,values.front().start-expected.front().start,copying));});
}
void ChordTrack::mouseMove(const juce::MouseEvent& e) {
    if(owner.knifeMode){setMouseCursor(juce::MouseCursor::CrosshairCursor);return;}
    const auto c=chordAt(e.position);
    setMouseCursor(c&&!owner.app.recording()?juce::MouseCursor(edgeAt(*c,e.position.x)?
        juce::MouseCursor::LeftRightResizeCursor:juce::MouseCursor::DraggingHandCursor):juce::MouseCursor::NormalCursor);
}
void ChordTrack::mouseDoubleClick(const juce::MouseEvent& e) {if(owner.knifeMode)return;
    if(e.mods.isLeftButtonDown()&&e.x>=Arrangement::left)
        owner.run([&]{const auto c=chordAt(e.position);if(c)edit(c,c->start);else create(tickAt(e.position.x));});
}
bool ChordTrack::keyPressed(const juce::KeyPress& key) {
    if(key.getKeyCode()==juce::KeyPress::escapeKey){cancel();return true;}
    if(original||group.selecting)return true; // project shortcuts cannot commit midway through preview
    if(selected&&!key.getModifiers().isAnyModifierKeyDown()&&(key.getKeyCode()==juce::KeyPress::deleteKey||key.getKeyCode()==juce::KeyPress::backspaceKey||key.getKeyCode()==juce::KeyPress::returnKey)){
        const auto p=owner.project();const auto it=std::find_if(p->chords.begin(),p->chords.end(),[&](const auto& c){return c.id==*selected;});
        if(it!=p->chords.end()){const auto c=*it;owner.run([&]{if(key.getKeyCode()!=juce::KeyPress::returnKey)removeSelected();else edit(c,c.start);});}
        return true;
    }
    return owner.workspaceShortcut(key);
}
void ChordTrack::focusLost(FocusChangeType) { cancel(); }
} // namespace ui
