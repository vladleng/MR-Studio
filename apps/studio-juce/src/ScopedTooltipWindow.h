#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

namespace ui {
// JUCE polls the component under the pointer anywhere on the same native peer.
class ScopedTooltipWindow final : public juce::TooltipWindow {
public:
    explicit ScopedTooltipWindow(juce::Component& scope)
        : juce::TooltipWindow(&scope,600), root(scope) { root.addMouseListener(this,true); }
    ~ScopedTooltipWindow() override { root.removeMouseListener(this); }
    juce::String getTipFor(juce::Component& target) override {
        if(&target!=&root&&!root.isParentOf(&target))return {};
        return juce::TooltipWindow::getTipFor(target);
    }
    void mouseExit(const juce::MouseEvent& event) override {
        if(!root.getLocalBounds().contains(event.getEventRelativeTo(&root).getPosition()))hideTip();
    }
private:
    juce::Component& root;
};
}
