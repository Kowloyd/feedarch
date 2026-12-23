#pragma once
#include "PluginProcessor.h"

class Look final : public juce::LookAndFeel_V4 {
public:
    Look();
    void drawRotarySlider(juce::Graphics&, int x, int y, int w, int h, float pos, float start, float end, juce::Slider&) override;
    void drawButtonBackground(juce::Graphics&, juce::Button&, const juce::Colour&, bool over, bool down) override;
    juce::Font getTextButtonFont(juce::TextButton&, int height) override;
    juce::Font getComboBoxFont(juce::ComboBox&) override;
    juce::Label* createSliderTextBox(juce::Slider&) override;
};

// One parameter as a knob, a menu or a switch, whichever suits it.
class Control final : public juce::Component {
public:
    Control(FeedarchProcessor&, feedarch::Param, const juce::String& label);
    void refresh();
    void resized() override;
    void paint(juce::Graphics&) override;
    int cells() const noexcept { return menu_ ? 2 : 1; }

private:
    void chooseTarget();
    FeedarchProcessor& processor_;
    EngineParameter& parameter_;
    juce::String label_;
    std::unique_ptr<juce::Slider> knob_;
    std::unique_ptr<juce::ComboBox> menu_;
    std::unique_ptr<juce::TextButton> button_;
    float shown_ = std::numeric_limits<float>::quiet_NaN();
};

// All 64 connections. Drag up or down on a cell; double-click for zero.
class MatrixView final : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit MatrixView(FeedarchProcessor& p) : processor_(p) {}
    void paint(juce::Graphics&) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;

private:
    juce::Rectangle<float> cell(int from, int to) const;
    bool find(juce::Point<float>, int& from, int& to) const;
    FeedarchProcessor& processor_;
    int from_ = -1, to_ = -1;
    bool dragging_ = false;
    float start_ = 0.0f;
};

class FeedarchEditor final : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit FeedarchEditor(FeedarchProcessor&);
    ~FeedarchEditor() override;
    void paint(juce::Graphics&) override;
    void resized() override;
    void showPage(int page); // 0-7 lines, then Master, Evolution, Infinite, Modulation 1 and 2

private:
    struct Group {
        juce::String title;
        std::vector<std::unique_ptr<Control>> controls;
        juce::Rectangle<int> bounds;
    };
    class Canvas final : public juce::Component {
    public:
        explicit Canvas(FeedarchEditor& e) : editor_(e) {}
        void paint(juce::Graphics&) override;
        void resized() override;

    private:
        FeedarchEditor& editor_;
    };
    void timerCallback() override;
    void build();
    void layout();
    void paintCanvas(juce::Graphics&);
    void say(const juce::String&);

    static constexpr int kWidth = 1180, kHeight = 760;
    FeedarchProcessor& processor_;
    Look look_;
    Canvas canvas_{*this}; // everything is laid out at kWidth x kHeight and scaled as a whole
    juce::TooltipWindow tips_{this, 600};
    juce::OwnedArray<juce::TextButton> pages_, enabled_, scenes_;
    juce::TextButton random_{"RANDOM"}, mutate_{"MUTATE"}, back_{"<"}, forward_{">"}, infinite_{"INFINITE"}, record_{"REC"}, store_{"STORE"}, edit_{"EDIT"}, knobs_{"KNOBS"}, saveSound_{"SAVE SOUND"};
    juce::ComboBox scope_;
    juce::Slider amount_;
    std::vector<std::unique_ptr<Control>> fixed_;
    MatrixView matrix_{processor_};
    std::vector<Group> groups_;
    int page_ = 0;
    juce::String message_;
    int messageTicks_ = 0;
};
