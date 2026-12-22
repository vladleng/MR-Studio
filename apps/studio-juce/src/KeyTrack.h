#pragma once
#include "Controls.h"
#include <mrs/core.hpp>
namespace ui {
class Desktop;
class Arrangement;
juce::String keyCaption(const std::optional<mrs::ProjectKey>&);
class KeyTrack final : public juce::Component {
public:
    KeyTrack(Desktop&,Arrangement&);
    void paint(juce::Graphics&) override;
    void resized() override;
    void sync(bool replaced=false);
    void updateCaption(const mrs::KeyPoint&);
    void edit(std::optional<mrs::KeyPoint>,std::int64_t bar,juce::Component* anchor=nullptr,
              std::optional<juce::Point<int>> screen={});
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;
    bool keyPressed(const juce::KeyPress&) override;
    void focusLost(FocusChangeType) override { cancel(); }
    void clearSelection(){selected.reset();cancel();}
    bool hasSelection()const{return selected.has_value();}
    bool dragging()const{return original.has_value();}
    void removeSelected();
    void cancel();
private:
    Desktop& owner;
    Arrangement& arrangement;
    juce::ComboBox list;
    juce::TextButton add{"+"};
    std::optional<std::int64_t> selected;
    std::optional<mrs::KeyPoint> original,preview;
    std::vector<mrs::KeyPoint> captured,listed;
    mrs::TimeMap capturedTime;
    std::shared_ptr<mrs::IProjectStore> store;
    double zoom{},scroll{};
    float dragX{};
    std::int64_t dragBar{};
    void selectOnly();
    float xAt(std::int64_t)const;
    std::int64_t barAt(float)const;
    std::optional<mrs::KeyPoint> pointAt(float)const;
};
}
