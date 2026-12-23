// Loads the built VST3 the way a host does, and checks the wrapper directly as well.
#include <iostream>

#include "PluginEditor.h"
#include "PluginProcessor.h"

using namespace feedarch;

static int failures = 0;
#define CHECK(ok, text) do { if (!(ok)) { ++failures; std::cout << "FAIL line " << __LINE__ << ": " << text << "\n"; } } while (false)

namespace {
struct Head : juce::AudioPlayHead {
    double seconds = 0.0;
    juce::Optional<PositionInfo> getPosition() const override {
        PositionInfo p;
        p.setIsPlaying(true);
        p.setTimeInSeconds(seconds);
        p.setBpm(120.0);
        p.setPpqPosition(seconds * 2.0);
        return p;
    }
};

juce::AudioBuffer<float> testSound(int n) {
    juce::AudioBuffer<float> b(2, n);
    for (int i = 0; i < n; ++i) {
        const double t = i / 48000.0, g = t < 1.0 ? 0.3 * std::exp(-4.0 * std::fmod(t, 0.25)) : 0.0;
        b.setSample(0, i, static_cast<float>(g * std::sin(1382.3 * t)));
        b.setSample(1, i, static_cast<float>(g * std::sin(2073.5 * t)));
    }
    return b;
}

juce::AudioBuffer<float> play(juce::AudioProcessor& p, juce::AudioBuffer<float> x, int block, Head* head = nullptr) {
    juce::MidiBuffer midi;
    p.setPlayHead(head);
    for (int at = 0; at < x.getNumSamples(); at += block) {
        const int n = std::min(block, x.getNumSamples() - at);
        if (head) head->seconds = at / 48000.0;
        float* c[] = {x.getWritePointer(0, at), x.getWritePointer(1, at)};
        juce::AudioBuffer<float> part(c, 2, n);
        const juce::ScopedLock lock(p.getCallbackLock());
        p.processBlock(part, midi);
    }
    p.setPlayHead(nullptr);
    return x;
}

double worst(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) {
    double d = 0.0;
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < a.getNumSamples(); ++i) d = std::max(d, static_cast<double>(std::abs(a.getSample(c, i) - b.getSample(c, i))));
    return d;
}

void pump(int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }

void save(juce::Component& c, const juce::File& f) {
    f.deleteFile();
    juce::FileOutputStream out(f);
    juce::PNGImageFormat().writeImageToStream(c.createComponentSnapshot(c.getLocalBounds(), true, 1.0f), out);
}

void testWrapper(const juce::File& pictures) {
    FeedarchProcessor p;
    p.setPlayConfigDetails(2, 2, 48000, 512);
    p.prepareToPlay(48000, 512);
    CHECK(p.getParameters().size() == static_cast<int>(kNumParams), "parameter count");
    const auto x = testSound(48000 * 3);

    // The plugin must sound exactly like the engine.
    ParameterValues v = randomize(defaultValues(), {}, {}, 77);
    p.applyValues(v);
    CHECK(p.currentValues() == v, "values are not applied exactly");
    p.prepareToPlay(48000, 512);
    Head head;
    const auto y = play(p, x, 512, &head);
    AudioEngine e;
    e.prepare(48000);
    e.parameters().setAll(v);
    auto z = x;
    for (int at = 0; at < z.getNumSamples(); at += 512) {
        const int n = std::min(512, z.getNumSamples() - at);
        e.setTransport({true, at / 48000.0, at / 24000.0, 120.0});
        const float* in[] = {z.getReadPointer(0, at), z.getReadPointer(1, at)};
        float* out[] = {z.getWritePointer(0, at), z.getWritePointer(1, at)};
        e.process(in, 2, out, 2, n);
    }
    CHECK(worst(y, z) == 0.0, "plugin and engine differ by " << worst(y, z));
    CHECK(y.getMagnitude(96000, 48000) > 1e-3f, "the test sound has no tail, so the comparison says nothing");

    // Text both ways, for every parameter.
    for (std::size_t i = 0; i < kNumParams; ++i) {
        auto& q = p.parameter(static_cast<Param>(i));
        for (const float n : {0.0f, 0.3f, 0.7f, 1.0f}) {
            const float a = q.toHost(q.fromHost(n)), b = q.getValueForText(q.getText(n, 0));
            CHECK(std::abs(a - b) < 0.02f, q.paramID << " text '" << q.getText(n, 0) << "' reads back as " << b << " instead of " << a);
        }
    }

    // Scenes, state and the held sound.
    p.storeScene(0);
    auto other = randomize(defaultValues(), {}, {}, 78);
    p.applyValues(other);
    p.storeScene(1);
    p.saveSoundWithProject = false;
    juce::MemoryBlock small, big;
    p.getStateInformation(small);
    auto plain = defaultValues(); // nothing that moves by itself and no tails outside the loops
    plain[static_cast<std::size_t>(lineParam(0, LineParam::Feedback))] = 100.0f;
    plain[static_cast<std::size_t>(lineParam(1, LineParam::Enabled))] = 1.0f;
    plain[static_cast<std::size_t>(lineParam(1, LineParam::Feedback))] = 100.0f;
    plain[static_cast<std::size_t>(Param::Infinite)] = 0.0f;
    p.applyValues(plain);
    play(p, x, 512);
    p.parameter(Param::Infinite).setValueNotifyingHost(1.0f);
    play(p, x, 512);
    p.saveSoundWithProject = true;
    p.getStateInformation(big);
    std::cout << "project data: " << small.getSize() / 1024 << " KB, with the sound " << big.getSize() / 1024 << " KB\n";
    juce::AudioBuffer<float> silence(2, 48000);
    silence.clear();
    const auto goesOn = play(p, silence, 512);
    FeedarchProcessor q;
    q.setPlayConfigDetails(2, 2, 48000, 512);
    q.setStateInformation(big.getData(), static_cast<int>(big.getSize()));
    q.prepareToPlay(48000, 512);
    q.prepareToPlay(48000, 512); // as many hosts do
    CHECK(q.currentValues() == p.currentValues() && q.sceneFilled(0) && q.sceneFilled(1) && !q.sceneFilled(2) && q.saveSoundWithProject, "state");
    const auto reopened = play(q, silence, 512);
    const float a = goesOn.getRMSLevel(0, 9600, 38400), b = reopened.getRMSLevel(0, 9600, 38400);
    CHECK(a > 1e-3f && std::abs(juce::Decibels::gainToDecibels(b / a)) < 0.2f, "held sound after reopening: " << b << " instead of " << a);
    q.setStateInformation(small.getData(), static_cast<int>(small.getSize()));
    CHECK(q.currentValues() == other, "state without sound");
    for (const int n : {0, 3, 8, 200}) q.setStateInformation(big.getData(), n); // cut off
    juce::MemoryBlock junk(5000, true);
    q.setStateInformation(junk.getData(), 5000);
    CHECK(q.currentValues() == other, "damaged data must change nothing");

    // Bypass: the input, as late as the plugin says.
    FeedarchProcessor r;
    r.setPlayConfigDetails(2, 2, 48000, 512);
    r.prepareToPlay(48000, 512);
    auto w = x;
    juce::MidiBuffer midi;
    for (int at = 0; at + 512 <= w.getNumSamples(); at += 512) {
        float* c[] = {w.getWritePointer(0, at), w.getWritePointer(1, at)};
        juce::AudioBuffer<float> part(c, 2, 512);
        r.processBlockBypassed(part, midi);
    }
    double off = 0.0;
    for (int i = 1000; i < 40000; ++i) off = std::max(off, static_cast<double>(std::abs(w.getSample(1, i) - x.getSample(1, i - r.getLatencySamples()))));
    CHECK(off == 0.0, "bypass differs by " << off);

    // Buttons: random in the background while audio runs, mutate, back and forward.
    const auto before = r.currentValues();
    CHECK(r.randomize(RandomScope::All, 1.0) && !r.randomize(RandomScope::All, 1.0), "random starts once");
    for (int i = 0; i < 600 && r.isRandomizing(); ++i) {
        play(r, silence, 512);
        pump(20);
    }
    const auto made = r.currentValues();
    CHECK(!r.isRandomizing() && made != before, "random did not finish");
    r.mutateOnce(0.4);
    CHECK(r.currentValues() != made, "mutate");
    r.go(-1);
    CHECK(r.currentValues() == made, "back");
    r.go(-1);
    CHECK(r.currentValues() == before && !r.canGo(-1), "back to the start");
    r.go(1);
    CHECK(r.currentValues() == made, "forward");
    r.storeScene(2);
    r.applyValues(defaultValues());
    r.parameter(controlParam(ControlParam::SceneSelect)).setValueNotifyingHost(r.parameter(controlParam(ControlParam::SceneSelect)).toHost(3.0f));
    r.editScene(2);
    CHECK(r.currentValues() == made, "edit scene");

    // The window, every page.
    r.parameter(controlParam(ControlParam::Evolution)).setValueNotifyingHost(1.0f);
    play(r, x, 512);
    std::unique_ptr<juce::AudioProcessorEditor> editor(r.createEditor());
    for (int page = 0; page < kNumLines + 5; ++page) {
        static_cast<FeedarchEditor&>(*editor).showPage(page);
        pump(60);
        if (page == 0 || page >= kNumLines) save(*editor, pictures.getChildFile("page-" + juce::String(page) + ".png"));
    }
    CHECK(r.currentValues()[0] == made[0], "opening the window changed a value");
}

void testInHost(const juce::String& file) {
    juce::AudioPluginFormatManager formats;
    formats.addDefaultFormats();
    juce::OwnedArray<juce::PluginDescription> found;
    for (auto* f : formats.getFormats()) f->findAllTypesForFile(found, file);
    CHECK(found.size() == 1, "the host finds " << found.size() << " plugins in " << file);
    if (found.isEmpty()) return;
    juce::String error;
    auto p = formats.createPluginInstance(*found[0], 48000, 512, error);
    CHECK(p != nullptr, error);
    if (!p) return;
    p->enableAllBuses();
    p->prepareToPlay(48000, 512);
    int feedback = -1;
    for (int i = 0; i < p->getParameters().size(); ++i)
        if (p->getParameters()[i]->getName(64) == "L1 feedback") feedback = i;
    CHECK(feedback >= 0, "no parameter 'L1 feedback'");
    std::cout << found[0]->name << " " << found[0]->version << ": " << p->getParameters().size() << " parameters, latency " << p->getLatencySamples() << " samples\n";
    CHECK(p->getLatencySamples() == 95 && std::isinf(p->getTailLengthSeconds()), "latency or tail: " << p->getTailLengthSeconds());
    if (feedback < 0) return;

    const auto level = [&](float setting) {
        p->getParameters()[feedback]->setValue(setting);
        p->prepareToPlay(48000, 512);
        return play(*p, testSound(48000 * 6), 512).getRMSLevel(0, 48000 * 5, 48000);
    };
    const float full = level(220.0f / 240.0f), little = level(130.0f / 240.0f); // 100 % and 10 %
    CHECK(full > 0.003f && little < 1e-4f, "automation of feedback: " << full << " against " << little);

    juce::MemoryBlock state;
    p->getStateInformation(state);
    p->getParameters()[feedback]->setValue(0.1f);
    play(*p, testSound(4800), 480);
    p->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    pump(100);
    CHECK(std::abs(p->getParameters()[feedback]->getValue() - 130.0f / 240.0f) < 1e-4f, "project reopened with feedback " << p->getParameters()[feedback]->getValue());

    // Audio on one thread, every parameter moving on another, and new sample rates in between.
    for (const double rate : {96000.0, 44100.0, 48000.0}) {
        p->prepareToPlay(rate, 512);
        std::atomic<bool> stop{false};
        std::thread audio([&] {
            juce::AudioBuffer<float> b(2, 32);
            juce::MidiBuffer midi;
            juce::Random r(3);
            while (!stop) {
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < 32; ++i) b.setSample(c, i, r.nextFloat() - 0.5f);
                p->processBlock(b, midi);
                if (!(b.getMagnitude(0, 32) <= 0.8913f)) stop = true, ++failures;
            }
        });
        juce::Random r(4);
        const auto until = juce::Time::getMillisecondCounter() + 4000;
        while (juce::Time::getMillisecondCounter() < until && !stop) {
            for (auto* q : p->getParameters()) q->setValueNotifyingHost(r.nextFloat());
            pump(1);
        }
        CHECK(!stop, "invalid output while parameters move");
        stop = true;
        audio.join();
    }
    p->releaseResources();
}
} // namespace

int main(int argc, char** argv) {
    const juce::ScopedJuceInitialiser_GUI gui;
    const auto pictures = argc > 2 ? juce::File(argv[2]) : juce::File::getSpecialLocation(juce::File::tempDirectory);
    testWrapper(pictures);
    if (argc > 1) testInHost(juce::String::fromUTF8(argv[1]));
    std::cout << (failures == 0 ? "PASSED\n" : "FAILED\n");
    return failures == 0 ? 0 : 1;
}
