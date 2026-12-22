#include "Desktop.h"

namespace ui {
void Desktop::setShellDesign(bool enabled) {
    if (enabled == (shellTheme != nullptr)) return;
    if (enabled) {
        shellTheme = std::make_unique<Theme>(!standaloneLive);
        shellTheme->applyPreview(DesignTokens::slate());
    }
    // Keep the Desktop parent, command callbacks, focus order and native owners.
    // Only these components borrow the scoped instance of the existing Theme.
    juce::Component* controls[]{&menu,&pointerTool,&knifeTool,&undo,&redo,&split,&duplicate,
        &zoomIn,&zoomOut,&fit,&snapButton,&clickButton,&countButton,
        &play,&pause,&stop,&record,&previous,&next,&loop,&editButton,&mixButton,&brows,
        &navigationMode,&projectTitle,
        &cpuReadout,&latencyReadout,&shellStatus,&shellTime,&projectKeyButton,&tempoReadout,&meterReadout};
    for (auto* control : controls) control->setLookAndFeel(enabled ? shellTheme.get() : nullptr);
    const auto tokens = DesignTokens::slate();
    for (auto* button : {&play,&pause,&stop,&record,&previous,&next,&loop})
        button->getProperties().set("mrShellTransport", enabled);
    for (auto* button : {&play,&pause,&stop,&record}) {
        if (enabled) {
            const auto role = button == &record ? ColourRole::error : button == &play ? ColourRole::on : button == &pause ? ColourRole::warning : ColourRole::raised;
            button->setColour(juce::TextButton::buttonOnColourId, tokens.colour(role));
        } else button->removeColour(juce::TextButton::buttonOnColourId);
    }
    shellTime.setJustificationType(juce::Justification::centred);
    if (!enabled) {
        play.setToggleState(false, juce::dontSendNotification);
        pause.setToggleState(false, juce::dontSendNotification);
        stop.setToggleState(false, juce::dontSendNotification);
        shellTheme.reset(); // All borrowers detached before the Theme is destroyed.
    } else refreshShell();
    resized();
    repaint();
}

void Desktop::layoutShell() {
    int x = 12;
    const auto place = [&x](juce::Component& control, int width) { control.setBounds(x, 32, width, 32); x += width + 4; };
    split.setVisible(false);place(pointerTool, 32); place(knifeTool, 32); x += 12;
    place(undo, 32); place(redo, 32); x += 8;
    place(duplicate, 32); x += 8;
    place(zoomIn, 32); place(zoomOut, 32); place(fit, 32); place(snapButton, 32);

    const int y = getHeight() - 36;
    x = transportStart();
    navigationMode.setBounds(x, y, 88, 32); x += 96;
    for (auto* button : {&play,&pause,&stop,&record,&previous,&next,&loop}) { button->setBounds(x, y, 36, 32); x += 40; }
    for(auto* button:{&clickButton,&countButton}){button->setBounds(x,y,32,32);x+=36;}
    shellTime.setBounds(standaloneLive?x+4:navigationMode.getX(),standaloneLive?y:y-20,72,18);
    x = getWidth() - 252;
    for (auto* button : {&editButton,&mixButton,&brows}) { button->setBounds(x, y, 76, 32); x += 80; }
    const int readoutLeft = inspectorButton.getRight() + 8;
    const int readoutRight = navigationMode.getX() - 8;
    shellStatus.setBounds(readoutLeft, getHeight() - 38, juce::jmin(360, readoutRight - readoutLeft), 18);
    cpuReadout.setBounds(readoutLeft, getHeight() - 20, 72, 16);
    audioCpuBar.setBounds(cpuReadout.getRight() + 4, getHeight() - 14, 80, 5);
    const int latencyLeft = audioCpuBar.getRight() + 12;
    latencyReadout.setBounds(latencyLeft, getHeight() - 20, juce::jmax(0,juce::jmin(208, readoutRight - latencyLeft)), 16);
    if(!standaloneLive&&readoutRight-latencyLeft<150){
        shellStatus.setBounds(readoutLeft,getHeight()-56,juce::jmax(0,readoutRight-readoutLeft),16);
        latencyReadout.setBounds(readoutLeft,getHeight()-38,juce::jmax(0,readoutRight-readoutLeft),16);
    }
}

void Desktop::refreshShell() {
    if (!shellTheme) return;
    const auto head = displayState();
    const auto tokens = DesignTokens::slate();
    auto colour = tokens.colour(ColourRole::text);
    juce::String state;
    if (app.engine()->metrics().processing_fault) { state = "PROCESSING FAULT"; colour = tokens.colour(ColourRole::error); }
    else if (message.isNotEmpty()) { state = "NOTICE / " + message; colour = tokens.colour(ColourRole::warning); }
    else if (head.count_remaining) { state = "COUNT-IN / " + juce::String(static_cast<double>(head.count_remaining) / project()->sample_rate, 1) + " s"; colour = tokens.colour(ColourRole::warning); }
    else if (app.recording()) { state = "RECORDING"; colour = tokens.colour(ColourRole::error); }
    else if (head.playback == mrs::PlaybackState::playing) { state = "PLAYING"; colour = tokens.colour(ColourRole::on); }
    else if (head.playback == mrs::PlaybackState::paused) { state = "PAUSED"; colour = tokens.colour(ColourRole::warning); }
    else state = "STOPPED";
    state += " / " + juce::String::fromUTF8(app.audio_name().c_str());
    shellStatus.setColour(juce::Label::textColourId, colour);
    shellStatus.setText(state, juce::dontSendNotification);
    shellStatus.setTooltip(state);
    shellStatus.setDescription(state);
    shellTime.setText(juce::String(static_cast<double>(head.sample) / project()->sample_rate, 2) + " s", juce::dontSendNotification);
    play.setToggleState(head.playback == mrs::PlaybackState::playing, juce::dontSendNotification);
    pause.setToggleState(head.playback == mrs::PlaybackState::paused, juce::dontSendNotification);
    stop.setToggleState(head.playback == mrs::PlaybackState::stopped, juce::dontSendNotification);
}

void Desktop::paintShell(juce::Graphics& g) {
    const auto tokens = DesignTokens::slate();
    const int footer = standaloneLive&&getWidth()>=1500?42:58;
    g.setColour(tokens.colour(ColourRole::window));
    g.fillRect(0, 26, getWidth(), arrangeArea.getY()-26);
    // Leave the fractional-scale boundary pixel owned by the accepted content.
    g.fillRect(0, getHeight() - footer + 1, getWidth(), footer - 1);
    g.setColour(tokens.colour(ColourRole::border));
    g.drawHorizontalLine(arrangeArea.getY()-1, 8.f, static_cast<float>(getWidth() - 8));
    g.drawHorizontalLine(getHeight() - footer + 1, 8.f, static_cast<float>(getWidth() - 8));
    for (const auto x : {undo.getX() - 6, split.getX() - 6, zoomIn.getX() - 6}) g.drawVerticalLine(x, 36.f, 60.f);
    if(assetSkin())return; // Icon-only transport in the user-approved SVG slice.
    const auto transport = navigationMode.getBounds().getUnion(loop.getBounds()).toFloat().expanded(6, 2);
    g.setColour(tokens.colour(ColourRole::deep));
    g.fillRoundedRectangle(transport, shellTheme->radius());
    g.setColour(tokens.colour(ColourRole::border));
    g.drawRoundedRectangle(transport, shellTheme->radius(), shellTheme->stroke());
}
}
