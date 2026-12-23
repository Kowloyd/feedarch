#include "PluginEditor.h"

using namespace feedarch;
using L = LineParam;
using C = ControlParam;

namespace {
const juce::Colour kBack(0xff14161a), kPanel(0xff1d2026), kEdge(0xff2c313a), kText(0xffdfe3ea), kDim(0xff8a919e), kOn(0xffe8a33d), kLive(0xff5fc3c9), kStop(0xffe05a4f);

juce::Font font(float size, bool bold = false) { return juce::Font(juce::FontOptions(size, bold ? juce::Font::bold : juce::Font::plain)); }

void setAsGesture(EngineParameter& p, float v) {
    p.beginChangeGesture();
    p.setValueNotifyingHost(p.toHost(v));
    p.endChangeGesture();
}

int indexOfId(int id) {
    for (std::size_t i = 0; i < kNumSoundParams; ++i)
        if (static_cast<int>(kParameterInfo[i].id) == id) return static_cast<int>(i);
    return -1;
}
} // namespace

// ---- look ---------------------------------------------------------------------------------------

Look::Look() {
    setColour(juce::ComboBox::backgroundColourId, kBack);
    setColour(juce::ComboBox::outlineColourId, kEdge);
    setColour(juce::ComboBox::textColourId, kText);
    setColour(juce::ComboBox::arrowColourId, kDim);
    setColour(juce::PopupMenu::backgroundColourId, kPanel);
    setColour(juce::PopupMenu::textColourId, kText);
    setColour(juce::PopupMenu::highlightedBackgroundColourId, kOn);
    setColour(juce::PopupMenu::highlightedTextColourId, kBack);
    setColour(juce::TextButton::buttonColourId, kPanel);
    setColour(juce::TextButton::buttonOnColourId, kOn);
    setColour(juce::TextButton::textColourOffId, kText);
    setColour(juce::TextButton::textColourOnId, kBack);
    setColour(juce::Slider::textBoxTextColourId, kText);
    setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour(juce::Slider::trackColourId, kOn);
    setColour(juce::Slider::backgroundColourId, kEdge);
    setColour(juce::Slider::thumbColourId, kText);
    setColour(juce::TooltipWindow::backgroundColourId, kPanel);
    setColour(juce::TooltipWindow::textColourId, kText);
}

juce::Label* Look::createSliderTextBox(juce::Slider& s) {
    auto* label = LookAndFeel_V4::createSliderTextBox(s);
    label->setFont(font(12.5f));
    return label;
}

juce::Font Look::getComboBoxFont(juce::ComboBox&) { return font(13.0f); }

juce::Font Look::getTextButtonFont(juce::TextButton&, int) { return font(12.5f, true); }

void Look::drawButtonBackground(juce::Graphics& g, juce::Button& b, const juce::Colour& colour, bool over, bool down) {
    const auto r = b.getLocalBounds().toFloat().reduced(0.5f);
    g.setColour(down ? colour.brighter(0.2f) : (over ? colour.brighter(0.08f) : colour));
    g.fillRoundedRectangle(r, 4.0f);
    g.setColour(b.getToggleState() ? colour : kEdge);
    g.drawRoundedRectangle(r, 4.0f, 1.0f);
}

void Look::drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float start, float end, juce::Slider& s) {
    const auto area = juce::Rectangle<int>(x, y, w, h).toFloat();
    const float radius = 0.5f * std::min(area.getWidth(), area.getHeight()) - 3.0f;
    const auto c = area.getCentre();
    const auto arc = [&](float r, float from, float to, juce::Colour colour, float width) {
        juce::Path p;
        p.addCentredArc(c.x, c.y, r, r, 0.0f, std::min(from, to), std::max(from, to), true);
        g.setColour(colour);
        g.strokePath(p, juce::PathStrokeType(width, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    };
    const auto angle = [&](double v) { return start + static_cast<float>(s.valueToProportionOfLength(v)) * (end - start); };
    const float now = start + pos * (end - start);
    arc(radius, start, end, kEdge, 3.0f);
    arc(radius, s.getMinimum() < 0.0 && s.getMaximum() > 0.0 ? angle(0.0) : start, now, kOn, 3.0f);
    // The value that really sounds, where movement or a scene has taken it somewhere else.
    if (const auto live = s.getProperties()["live"]; !live.isVoid() && std::abs(angle(live) - now) > 0.02f) {
        const float a = angle(live);
        g.setColour(kLive);
        g.fillEllipse(juce::Rectangle<float>(6.0f, 6.0f).withCentre(c.getPointOnCircumference(radius, a)));
    }
    g.setColour(kText);
    g.drawLine({c.getPointOnCircumference(0.35f * radius, now), c.getPointOnCircumference(0.72f * radius, now)}, 2.0f);
}

// ---- one control --------------------------------------------------------------------------------

Control::Control(FeedarchProcessor& processor, Param p, const juce::String& label) : processor_(processor), parameter_(processor.parameter(p)), label_(label) {
    const juce::String unit(parameter_.info().unit);
    const auto choices = choiceNames(parameter_.info());
    if (unit == "id") {
        button_ = std::make_unique<juce::TextButton>();
        button_->onClick = [this] { chooseTarget(); };
        addAndMakeVisible(*button_);
    } else if (unit == "switch") {
        button_ = std::make_unique<juce::TextButton>(label);
        button_->onClick = [this] { setAsGesture(parameter_, parameter_.value() >= 0.5f ? 0.0f : 1.0f); };
        addAndMakeVisible(*button_);
    } else if (!choices.isEmpty()) {
        menu_ = std::make_unique<juce::ComboBox>();
        menu_->addItemList(choices, 1);
        menu_->onChange = [this] { setAsGesture(parameter_, static_cast<float>(menu_->getSelectedId() - 1)); };
        addAndMakeVisible(*menu_);
    } else {
        knob_ = std::make_unique<juce::Slider>(juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow);
        const auto& info = parameter_.info();
        knob_->setNormalisableRange({static_cast<double>(info.min), static_cast<double>(info.max),
                                     [&info](double, double, double n) { return fromNormal(info, n); },
                                     [&info](double, double, double v) { return std::clamp(toNormal(info, v), 0.0, 1.0); },
                                     [this](double, double, double v) { return parameter_.stepped() ? std::round(v) : v; }});
        knob_->textFromValueFunction = [this](double v) { return parameter_.format(static_cast<float>(v)); };
        knob_->valueFromTextFunction = [this](const juce::String& t) { return static_cast<double>(parameter_.fromHost(parameter_.getValueForText(t))); };
        knob_->setDoubleClickReturnValue(true, static_cast<double>(info.def));
        knob_->setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        knob_->setColour(juce::Slider::textBoxTextColourId, kText);
        knob_->setTextBoxStyle(juce::Slider::TextBoxBelow, false, 78, 16);
        knob_->onDragStart = [this] { parameter_.beginChangeGesture(); };
        knob_->onDragEnd = [this] { parameter_.endChangeGesture(); };
        knob_->onValueChange = [this] {
            const auto v = static_cast<float>(knob_->getValue());
            shown_ = v;
            if (v != parameter_.value()) parameter_.setValueNotifyingHost(parameter_.toHost(v));
        };
        addAndMakeVisible(*knob_);
    }
    refresh();
    if (knob_) knob_->updateText(); // also where the value is the one a slider starts with
}

void Control::refresh() {
    const float v = parameter_.value();
    if (v != shown_) {
        shown_ = v;
        if (knob_ && !knob_->isMouseButtonDown()) knob_->setValue(static_cast<double>(v), juce::dontSendNotification);
        if (menu_) menu_->setSelectedId(juce::roundToInt(v) + 1, juce::dontSendNotification);
        if (button_ && parameter_.isBoolean()) button_->setToggleState(v >= 0.5f, juce::dontSendNotification);
        else if (button_) {
            const int i = indexOfId(juce::roundToInt(v));
            button_->setButtonText(i < 0 ? juce::String("Choose target") : processor_.parameter(static_cast<Param>(i)).getName(64));
        }
    }
    if (knob_ && parameter_.index() < kNumSoundParams) {
        const double live = static_cast<double>(processor_.engine().soundingValue(static_cast<Param>(parameter_.index())));
        auto& shown = knob_->getProperties();
        if (std::abs(toNormal(parameter_.info(), std::clamp(live, knob_->getMinimum(), knob_->getMaximum())) - knob_->valueToProportionOfLength(shown.getWithDefault("live", knob_->getMinimum()))) > 0.002 || !shown.contains("live")) {
            shown.set("live", std::clamp(live, knob_->getMinimum(), knob_->getMaximum()));
            knob_->repaint();
        }
    }
}

void Control::chooseTarget() {
    juce::PopupMenu menu;
    menu.addItem(1, "None");
    std::array<juce::PopupMenu, kNumLines + 1> parts;
    for (std::size_t i = 0; i < kNumSoundParams; ++i)
        if (juce::String(kParameterInfo[i].unit) != "switch" && juce::String(kParameterInfo[i].unit) != "choice")
            parts[static_cast<std::size_t>(kParameterInfo[i].line)].addItem(static_cast<int>(kParameterInfo[i].id) + 10, processor_.parameter(static_cast<Param>(i)).getName(64));
    for (int n = 0; n <= kNumLines; ++n) menu.addSubMenu(n == 0 ? juce::String("Master") : "Line " + juce::String(n), parts[static_cast<std::size_t>(n)]);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(*button_), [safe = juce::Component::SafePointer<Control>(this)](int r) {
        if (safe != nullptr && r > 0) setAsGesture(safe->parameter_, r == 1 ? 0.0f : static_cast<float>(r - 10));
    });
}

void Control::resized() {
    auto r = getLocalBounds();
    if (knob_) knob_->setBounds(r.withTrimmedTop(15));
    else if (menu_) menu_->setBounds(r.reduced(4, 0).withTrimmedTop(26).withHeight(24));
    else if (button_) button_->setBounds(r.reduced(4, 0).withTrimmedTop(26).withHeight(24));
}

void Control::paint(juce::Graphics& g) {
    if (button_ && parameter_.isBoolean()) return; // the button carries its own name
    g.setColour(kDim);
    g.setFont(font(12.0f));
    g.drawText(label_, getLocalBounds().withHeight(15), juce::Justification::centred);
}

// ---- matrix -------------------------------------------------------------------------------------

juce::Rectangle<float> MatrixView::cell(int from, int to) const {
    const float w = static_cast<float>(getWidth() - 20) / kNumLines, h = static_cast<float>(getHeight() - 20) / kNumLines;
    return juce::Rectangle<float>(20.0f + static_cast<float>(from) * w, 20.0f + static_cast<float>(to) * h, w, h).reduced(1.5f);
}

bool MatrixView::find(juce::Point<float> p, int& from, int& to) const {
    for (from = 0; from < kNumLines; ++from)
        for (to = 0; to < kNumLines; ++to)
            if (cell(from, to).expanded(1.5f).contains(p)) return true;
    from = to = -1;
    return false;
}

void MatrixView::paint(juce::Graphics& g) {
    g.setFont(font(11.0f));
    for (int a = 0; a < kNumLines; ++a) {
        g.setColour(processor_.parameter(lineParam(a, L::Enabled)).value() >= 0.5f ? kText : kDim.withAlpha(0.5f));
        g.drawText(juce::String(a + 1), cell(a, 0).withY(0.0f).withHeight(18.0f), juce::Justification::centred);
        g.drawText(juce::String(a + 1), cell(0, a).withX(0.0f).withWidth(16.0f), juce::Justification::centred);
        for (int b = 0; b < kNumLines; ++b) {
            const auto r = cell(a, b);
            const float v = processor_.parameter(sendParam(a, b)).value();
            const bool on = processor_.parameter(lineParam(a, L::Enabled)).value() >= 0.5f && processor_.parameter(lineParam(b, L::Enabled)).value() >= 0.5f;
            g.setColour(kBack);
            g.fillRoundedRectangle(r, 3.0f);
            if (v != 0.0f) {
                g.setColour((v > 0.0f ? kOn : kLive).withAlpha((on ? 0.25f : 0.08f) + (on ? 0.75f : 0.2f) * std::min(1.0f, std::abs(v) / 120.0f)));
                g.fillRoundedRectangle(r, 3.0f);
                g.setColour(on && std::abs(v) > 45.0f ? kBack : kText.withAlpha(on ? 1.0f : 0.5f));
                g.drawText(juce::String(juce::roundToInt(v)), r, juce::Justification::centred);
            }
            g.setColour(a == from_ && b == to_ ? kText : (a == b ? kDim.withAlpha(0.6f) : kEdge));
            g.drawRoundedRectangle(r, 3.0f, 1.0f);
        }
    }
}

void MatrixView::mouseMove(const juce::MouseEvent& e) {
    int from, to;
    find(e.position, from, to);
    if (from == from_ && to == to_) return;
    from_ = from;
    to_ = to;
    if (from < 0) setTooltip({});
    else if (from == to) setTooltip("Line " + juce::String(from + 1) + " into itself (its feedback)");
    else setTooltip("From line " + juce::String(from + 1) + " into line " + juce::String(to + 1));
    repaint();
}
void MatrixView::mouseExit(const juce::MouseEvent&) {
    if (!dragging_) from_ = to_ = -1;
    repaint();
}
void MatrixView::mouseDown(const juce::MouseEvent& e) {
    if (!find(e.position, from_, to_)) return;
    auto& p = processor_.parameter(sendParam(from_, to_));
    dragging_ = true;
    start_ = p.value();
    p.beginChangeGesture();
}
void MatrixView::mouseDrag(const juce::MouseEvent& e) {
    if (!dragging_) return;
    auto& p = processor_.parameter(sendParam(from_, to_));
    float v = std::clamp(start_ - static_cast<float>(e.getDistanceFromDragStartY()) * (e.mods.isShiftDown() ? 0.1f : 0.8f), -120.0f, 120.0f);
    if (std::abs(v) < 2.0f && !e.mods.isShiftDown()) v = 0.0f; // easy to switch off
    p.setValueNotifyingHost(p.toHost(v));
    repaint();
}
void MatrixView::mouseUp(const juce::MouseEvent&) {
    if (!dragging_) return;
    dragging_ = false;
    processor_.parameter(sendParam(from_, to_)).endChangeGesture();
}
void MatrixView::mouseDoubleClick(const juce::MouseEvent& e) {
    int from, to;
    if (find(e.position, from, to)) setAsGesture(processor_.parameter(sendParam(from, to)), 0.0f);
}

// ---- window -------------------------------------------------------------------------------------

FeedarchEditor::FeedarchEditor(FeedarchProcessor& p) : AudioProcessorEditor(p), processor_(p) {
    setLookAndFeel(&look_);
    addAndMakeVisible(canvas_);
    const auto add = [this](juce::Component& c) { canvas_.addAndMakeVisible(c); };

    const char* names[] = {"MASTER", "EVOLUTION", "INFINITE + MEMORY", "LFO", "MODULATION"};
    for (int i = 0; i < kNumLines + 5; ++i) {
        auto* b = pages_.add(new juce::TextButton(i < kNumLines ? "LINE " + juce::String(i + 1) : juce::String(names[i - kNumLines])));
        b->onClick = [this, i] { showPage(i); };
        add(*b);
        if (i < kNumLines) {
            auto* e = enabled_.add(new juce::TextButton("ON"));
            e->setTooltip("Switch line " + juce::String(i + 1) + " on or off");
            e->onClick = [this, i] {
                auto& on = processor_.parameter(lineParam(i, L::Enabled));
                setAsGesture(on, on.value() >= 0.5f ? 0.0f : 1.0f);
            };
            add(*e);
        }
    }
    scope_.addItemList({"All", "Routing", "Character", "Evolution"}, 1);
    scope_.setSelectedId(1, juce::dontSendNotification);
    amount_.setSliderStyle(juce::Slider::LinearHorizontal);
    amount_.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    amount_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 42, 20);
    amount_.setRange(0, 100, 1);
    amount_.setValue(100, juce::dontSendNotification);
    amount_.setTextValueSuffix("%");
    amount_.setTooltip("How far RANDOM and MUTATE go");
    random_.setTooltip("A new sound. FEEDARCH listens to several and picks one, which takes a second or two.");
    random_.onClick = [this] {
        if (processor_.randomize(static_cast<RandomScope>(scope_.getSelectedId() - 1), 0.01 * amount_.getValue())) say("Listening for a good one...");
    };
    mutate_.setTooltip("Changes the sound a little and keeps its character");
    mutate_.onClick = [this] { processor_.mutateOnce(0.01 * amount_.getValue()); };
    back_.setTooltip("Previous sound");
    back_.onClick = [this] { processor_.go(-1); };
    forward_.setTooltip("Next sound");
    forward_.onClick = [this] { processor_.go(1); };
    infinite_.setTooltip("Holds what is in the loops for as long as you like");
    infinite_.onClick = [this] {
        auto& i = processor_.parameter(Param::Infinite);
        setAsGesture(i, i.value() >= 0.5f ? 0.0f : 1.0f);
    };
    record_.setTooltip("Records the output to Music/FEEDARCH as a 24-bit WAV");
    record_.onClick = [this] {
        const bool was = processor_.engine().capture().state() != SoundCaptureEngine::State::Idle;
        if (!processor_.toggleRecording()) say("Cannot record: " + juce::String(processor_.engine().capture().error()));
        else if (was) say("Saved: " + processor_.recordingFile().getFullPathName());
    };
    saveSound_.setTooltip("Saves what is in the loops with the project. Projects grow by tens of megabytes.");
    saveSound_.onClick = [this] { processor_.saveSoundWithProject = !processor_.saveSoundWithProject; };
    store_.setClickingTogglesState(true);
    store_.setTooltip("Press this, then A, B, C or D, to store what you hear");
    edit_.setTooltip("Puts the playing scene on the knobs, to change it");
    edit_.onClick = [this] {
        const int s = juce::roundToInt(processor_.parameter(controlParam(C::SceneSelect)).value()) - 1;
        if (s >= 0) processor_.editScene(s);
    };
    knobs_.setTooltip("Back to the knobs");
    knobs_.onClick = [this] { setAsGesture(processor_.parameter(controlParam(C::SceneSelect)), 0.0f); };
    for (juce::Component* c : std::initializer_list<juce::Component*>{&random_, &mutate_, &back_, &forward_, &infinite_, &record_, &saveSound_, &store_, &edit_, &knobs_, &scope_, &amount_, &matrix_}) add(*c);
    for (int s = 0; s < kNumScenes; ++s) {
        auto* b = scenes_.add(new juce::TextButton(juce::String::charToString(static_cast<juce::juce_wchar>('A' + s))));
        b->onClick = [this, s, b] {
            const juce::String name = b->getButtonText();
            if (store_.getToggleState()) {
                processor_.storeScene(s);
                store_.setToggleState(false, juce::dontSendNotification);
                say("Stored in scene " + name);
            } else if (processor_.sceneFilled(s)) setAsGesture(processor_.parameter(controlParam(C::SceneSelect)), static_cast<float>(s + 1));
            else say("Scene " + name + " is empty. Press STORE, then " + name + ".");
        };
        add(*b);
    }
    const auto fix = [&](Param q, const char* label) {
        fixed_.push_back(std::make_unique<Control>(processor_, q, label));
        add(*fixed_.back());
    };
    fix(Param::InputLevel, "Input");
    fix(Param::Mix, "Mix");
    fix(Param::OutputLevel, "Output");
    fix(controlParam(C::SceneTime), "Glide");
    fix(controlParam(C::SceneMorph), "Morph");
    fix(controlParam(C::SceneMorphTo), "Morph to");

    build();
    setResizable(true, true);
    getConstrainer()->setFixedAspectRatio(static_cast<double>(kWidth) / kHeight);
    setResizeLimits(kWidth * 6 / 10, kHeight * 6 / 10, kWidth * 2, kHeight * 2);
    setSize(kWidth, kHeight);
    timerCallback();
    startTimerHz(30);
}

FeedarchEditor::~FeedarchEditor() {
    stopTimer();
    setLookAndFeel(nullptr);
}

void FeedarchEditor::say(const juce::String& s) {
    message_ = s;
    messageTicks_ = 180;
    canvas_.repaint(0, kHeight - 30, kWidth, 30);
}

void FeedarchEditor::showPage(int page) {
    page_ = page;
    build();
    layout();
    canvas_.repaint();
}

void FeedarchEditor::build() {
    groups_.clear();
    using Items = std::vector<std::pair<Param, const char*>>;
    const auto group = [this](const juce::String& title, const Items& items) {
        Group g;
        g.title = title;
        for (const auto& [p, label] : items) {
            g.controls.push_back(std::make_unique<Control>(processor_, p, label));
            canvas_.addAndMakeVisible(*g.controls.back());
        }
        groups_.push_back(std::move(g));
    };
    if (page_ < kNumLines) {
        const auto l = [this](L p) { return lineParam(page_, p); };
        group("LOOP", {{l(L::Delay), "Delay"}, {l(L::Feedback), "Feedback"}, {l(L::Pitch), "Pitch"}, {l(L::FinePitch), "Fine"}, {l(L::ModDepth), "Wobble"}, {l(L::ModRate), "Rate"}, {l(L::Freeze), "Freeze"}});
        group("FILTER", {{l(L::FilterType), "Type"}, {l(L::FilterFreq), "Frequency"}, {l(L::Resonance), "Resonance"}});
        group("DISTORTION", {{l(L::SaturationType), "Type"}, {l(L::Saturation), "Amount"}});
        group("RESONATOR", {{l(L::ResonatorModel), "Model"}, {l(L::Resonator), "Amount"}, {l(L::ResonatorTune), "Tune"}, {l(L::ResonatorDecay), "Decay"}});
        group("GRAINS", {{l(L::Grain), "Amount"}, {l(L::GrainSize), "Size"}, {l(L::GrainDensity), "Density"}, {l(L::GrainSpray), "Spray"}, {l(L::GrainReverse), "Reverse"}, {l(L::GrainScatter), "Scatter"}});
        group("SPECTRAL", {{l(L::Spectral), "Amount"}, {l(L::SpectralSmear), "Smear"}, {l(L::SpectralShift), "Shift"}, {l(L::SpectralWarp), "Warp"}, {l(L::SpectralFreeze), "Freeze"}});
        group("TIME", {{l(L::Time), "Amount"}, {l(L::TimeSpeed), "Speed"}, {l(L::TimeSegment), "Segment"}});
        group("SPACE", {{l(L::Diffusion), "Diffusion"}, {l(L::SpaceSize), "Size"}, {l(L::Swirl), "Swirl"}, {l(L::Distance), "Distance"}, {l(L::Movement), "Movement"}, {l(L::MoveRate), "Rate"}});
        group("LEVEL", {{l(L::InputLevel), "Input"}, {l(L::Mix), "Mix"}, {l(L::Pan), "Pan"}, {l(L::Width), "Width"}, {l(L::OutputLevel), "Output"}, {l(L::Mute), "Mute"}, {l(L::Solo), "Solo"}});
        return;
    }
    const auto c = [](C p) { return controlParam(p); };
    switch (page_ - kNumLines) {
        case 0:
            group("FILTER", {{Param::MasterFilterType, "Type"}, {Param::MasterFilter, "Frequency"}, {Param::MasterResonance, "Resonance"}});
            group("DYNAMICS", {{Param::MasterSaturation, "Saturation"}, {Param::MasterCompressor, "Compressor"}});
            group("REVERB", {{Param::Reverb, "Amount"}, {Param::ReverbSize, "Size"}, {Param::ReverbDecay, "Decay"}, {Param::ReverbDamping, "Damping"}});
            group("STEREO", {{Param::MasterWidth, "Width"}, {Param::MasterMovement, "Movement"}, {Param::MasterMoveRate, "Rate"}});
            group("QUALITY", {{Param::Oversampling, "Oversampling"}});
            break;
        case 1:
            group("EVOLUTION", {{c(C::Evolution), "Evolve"}, {c(C::EvolutionAmount), "Amount"}, {c(C::EvolutionSpeed), "Speed"}, {c(C::Complexity), "Complexity"}, {c(C::Randomness), "Randomness"}, {c(C::MutationDepth), "Depth"}, {c(C::Stability), "Stability"}, {c(C::Growth), "Growth"}, {c(C::Decay), "Decay"}});
            group("SCULPTOR", {{c(C::SculptorMode), "Shape"}, {c(C::SculptorTime), "Time"}, {c(C::SculptorIntensity), "Intensity"}});
            group("LIFE", {{Param::Regeneration, "Regeneration"}});
            group("REPEATABLE", {{c(C::Seed), "Seed"}});
            break;
        case 2:
            group("INFINITE", {{Param::Infinite, "Infinite"}, {Param::InfiniteRelease, "Release"}, {Param::InfiniteInput, "New input"}, {Param::Propagation, "Propagate"}, {Param::InfiniteFreeze, "Freeze all"}});
            group("MEMORY: LAST 60 SECONDS", {{Param::MemorySource, "Remember"}, {Param::MemoryMode, "Play as"}, {Param::MemoryPosition, "Seconds ago"}, {Param::MemoryLength, "Length"}, {Param::MemorySpeed, "Speed"}, {Param::MemoryHold, "Hold"}});
            group("MEMORY GOES TO", {{Param::MemoryToLines, "Lines"}, {Param::MemoryToOutput, "Output"}, {Param::MemoryRegeneration, "Regenerate"}});
            break;
        case 3:
            for (int i = 0; i < kNumLfos; ++i)
                group("LFO " + juce::String(i + 1), {{lfoParam(i, LfoParam::Shape), "Shape"}, {lfoParam(i, LfoParam::Rate), "Rate"}, {lfoParam(i, LfoParam::Sync), "Sync"}, {lfoParam(i, LfoParam::Division), "Division"}});
            for (int i = 0; i < kNumFollowers; ++i)
                group("FOLLOWER " + juce::String(i + 1), {{followerParam(i, FollowerParam::Source), "Listens to"}, {followerParam(i, FollowerParam::Attack), "Attack"}, {followerParam(i, FollowerParam::Release), "Release"}, {followerParam(i, FollowerParam::Gain), "Gain"}});
            break;
        default:
            for (int i = 0; i < kNumSlots; ++i) group(juce::String(i + 1), {{slotParam(i, SlotParam::Source), "From"}, {slotParam(i, SlotParam::Target), "To"}, {slotParam(i, SlotParam::Amount), "Amount"}});
    }
}

void FeedarchEditor::Canvas::paint(juce::Graphics& g) { editor_.paintCanvas(g); }
void FeedarchEditor::Canvas::resized() { editor_.layout(); }
void FeedarchEditor::paint(juce::Graphics& g) { g.fillAll(kBack); }

void FeedarchEditor::resized() {
    canvas_.setTransform(juce::AffineTransform::scale(static_cast<float>(getWidth()) / kWidth, static_cast<float>(getHeight()) / kHeight));
    canvas_.setBounds(0, 0, kWidth, kHeight);
}

void FeedarchEditor::layout() {
    if (canvas_.getWidth() == 0) return;
    // Top: what makes new sounds, and the levels.
    int x = 150;
    const auto place = [&x](juce::Component& c, int w, int y = 18, int h = 30) {
        c.setBounds(x, y, w, h);
        x += w + 6;
    };
    place(random_, 84);
    place(scope_, 100);
    place(mutate_, 80);
    place(amount_, 150);
    place(back_, 30);
    place(forward_, 30);
    x += 12;
    place(infinite_, 92);
    place(record_, 66);
    place(saveSound_, 104);
    for (std::size_t i = 0; i < 3; ++i) fixed_[i]->setBounds(kWidth - 232 + static_cast<int>(i) * 74, 2, 74, 70);

    // Left: lines and pages. Below them the matrix.
    for (int i = 0; i < kNumLines; ++i) {
        pages_[i]->setBounds(12, 88 + i * 33, 96, 28);
        enabled_[i]->setBounds(112, 88 + i * 33, 40, 28);
    }
    for (int i = 0; i < 5; ++i) pages_[kNumLines + i]->setBounds(164, 88 + i * 33, 144, 28);
    matrix_.setBounds(12, 380, 296, 296);

    // Bottom: scenes.
    x = 330;
    place(knobs_, 74, 700, 34);
    for (auto* s : scenes_) place(*s, 48, 700, 34);
    x += 8;
    place(store_, 70, 700, 34);
    place(edit_, 60, 700, 34);
    fixed_[3]->setBounds(x + 14, 682, 80, 72);
    fixed_[4]->setBounds(x + 96, 682, 80, 72);
    fixed_[5]->setBounds(x + 178, 682, 110, 72);

    // The open page.
    constexpr int cellW = 78, cellH = 74, left = 324, right = kWidth - 12;
    int gx = left, gy = 88;
    const bool rows = page_ == kNumLines + 4;
    for (std::size_t n = 0; n < groups_.size(); ++n) {
        auto& group = groups_[n];
        if (rows) {
            // Sixteen connections in two columns.
            const int w = (right - left - 10) / 2, h = 72;
            group.bounds = {left + static_cast<int>(n % 2) * (w + 10), 88 + static_cast<int>(n / 2) * (h + 1), w, h - 3};
            auto r = group.bounds.withTrimmedLeft(30);
            group.controls[0]->setBounds(r.removeFromLeft(110));
            group.controls[1]->setBounds(r.removeFromLeft(190));
            group.controls[2]->setBounds(r.removeFromLeft(80));
            continue;
        }
        int cells = 0;
        for (const auto& c : group.controls) cells += c->cells();
        const int w = cells * cellW * 9 / 10 + 14;
        if (gx + w > right) {
            gx = left;
            gy += cellH + 32;
        }
        group.bounds = {gx, gy, w, cellH + 24};
        int cx = gx + 7;
        for (const auto& c : group.controls) {
            const int cw = c->cells() * cellW * 9 / 10;
            c->setBounds(cx, gy + 20, cw, cellH);
            cx += cw;
        }
        gx += w + 8;
    }
}

void FeedarchEditor::paintCanvas(juce::Graphics& g) {
    g.fillAll(kBack);
    g.setColour(kPanel);
    g.fillRect(0, 0, kWidth, 74);
    g.fillRect(0, 684, kWidth, kHeight - 684);
    g.setColour(kText);
    g.setFont(font(21.0f, true));
    g.drawText("FEEDARCH", 14, 18, 130, 30, juce::Justification::centredLeft);
    g.setColour(kDim);
    g.setFont(font(12.0f, true));
    g.drawText("FROM LINE (ACROSS) INTO LINE (DOWN)", 12, 358, 296, 18, juce::Justification::centredLeft);
    for (const auto& group : groups_) {
        g.setColour(kPanel);
        g.fillRoundedRectangle(group.bounds.toFloat(), 5.0f);
        g.setColour(kDim);
        if (page_ == kNumLines + 4) g.drawText(group.title, group.bounds.withWidth(30), juce::Justification::centred);
        else g.drawText(group.title, group.bounds.withHeight(20).withTrimmedLeft(10), juce::Justification::centredLeft);
    }
    // Bottom left: a message, or how the loops are doing.
    const auto area = juce::Rectangle<int>(14, 690, 300, 60);
    g.setFont(font(13.0f));
    if (messageTicks_ > 0) {
        g.setColour(kText);
        g.drawFittedText(message_, area, juce::Justification::centredLeft, 3);
        return;
    }
    const int scene = juce::roundToInt(processor_.parameter(controlParam(C::SceneSelect)).value());
    auto& e = processor_.engine();
    juce::String text;
    if (scene > 0) text = "Scene " + juce::String::charToString(static_cast<juce::juce_wchar>('A' + scene - 1)) + " plays. The knobs wait; EDIT brings it to them.\n";
    text << "Loop level " << juce::roundToInt(100.0f * e.loopGain()) << " %";
    if (const float held = juce::Decibels::gainToDecibels(e.governorGain()); held < -0.1f) text << ", held back " << juce::String(-held, 1) << " dB";
    if (e.capture().state() != SoundCaptureEngine::State::Idle) text << "\nRecording " << juce::String(e.capture().secondsRecorded(), 1) << " s";
    g.setColour(kDim);
    g.drawFittedText(text, area, juce::Justification::centredLeft, 3);
}

void FeedarchEditor::timerCallback() {
    for (auto& c : fixed_) c->refresh();
    for (auto& group : groups_)
        for (auto& c : group.controls) c->refresh();
    for (int i = 0; i < pages_.size(); ++i) pages_[i]->setToggleState(i == page_, juce::dontSendNotification);
    for (int i = 0; i < enabled_.size(); ++i) enabled_[i]->setToggleState(processor_.parameter(lineParam(i, L::Enabled)).value() >= 0.5f, juce::dontSendNotification);
    const int scene = juce::roundToInt(processor_.parameter(controlParam(C::SceneSelect)).value());
    knobs_.setToggleState(scene == 0, juce::dontSendNotification);
    for (int s = 0; s < kNumScenes; ++s) {
        scenes_[s]->setToggleState(scene == s + 1, juce::dontSendNotification);
        scenes_[s]->setColour(juce::TextButton::textColourOffId, processor_.sceneFilled(s) ? kText : kDim.withAlpha(0.5f));
    }
    edit_.setEnabled(scene > 0);
    random_.setEnabled(!processor_.isRandomizing());
    mutate_.setEnabled(!processor_.isRandomizing());
    back_.setEnabled(processor_.canGo(-1));
    forward_.setEnabled(processor_.canGo(1));
    infinite_.setToggleState(processor_.parameter(Param::Infinite).value() >= 0.5f, juce::dontSendNotification);
    saveSound_.setToggleState(processor_.saveSoundWithProject, juce::dontSendNotification);
    const bool recording = processor_.engine().capture().state() != SoundCaptureEngine::State::Idle;
    record_.setColour(juce::TextButton::buttonOnColourId, kStop);
    record_.setToggleState(recording, juce::dontSendNotification);
    record_.setButtonText(recording ? "STOP" : "REC");
    if (messageTicks_ > 0) --messageTicks_;
    matrix_.repaint();
    canvas_.repaint(0, 684, 320, kHeight - 684);
}
