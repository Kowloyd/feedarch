#pragma once
#include <juce_audio_utils/juce_audio_utils.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "feedarch/Audition.h"
#include "feedarch/MutateEngine.h"

// Names for a "choice" parameter; empty if plain numbers are meant.
juce::StringArray choiceNames(const feedarch::ParameterInfo& info);

// One engine parameter as the host sees it. Its ID is the permanent key, such as "line1.delay".
class EngineParameter final : public juce::AudioProcessorParameterWithID {
public:
    explicit EngineParameter(std::size_t index);

    float value() const noexcept { return value_.load(std::memory_order_relaxed); }
    void setExactly(float v) noexcept { value_.store(v, std::memory_order_relaxed); } // the host is not told
    float toHost(float v) const noexcept;
    float fromHost(float n) const noexcept;
    const feedarch::ParameterInfo& info() const noexcept { return info_; }
    std::size_t index() const noexcept { return index_; }
    bool stepped() const noexcept { return stepped_; }
    juce::String format(float v) const;

    float getValue() const override { return toHost(value()); }
    void setValue(float n) override { setExactly(fromHost(n)); }
    float getDefaultValue() const override { return toHost(info_.def); }
    int getNumSteps() const override;
    bool isDiscrete() const override { return stepped_; }
    bool isBoolean() const override;
    bool isAutomatable() const override;
    juce::String getText(float n, int maxLength) const override;
    float getValueForText(const juce::String& text) const override;

private:
    const std::size_t index_;
    const feedarch::ParameterInfo& info_;
    const bool stepped_;
    const juce::StringArray choices_;
    std::atomic<float> value_;
};

class FeedarchProcessor final : public juce::AudioProcessor, private juce::AsyncUpdater {
public:
    FeedarchProcessor();
    ~FeedarchProcessor() override;

    // ---- for the editor (message thread) ----
    EngineParameter& parameter(feedarch::Param p) const { return *parameters_[static_cast<std::size_t>(p)]; }
    feedarch::ParameterValues currentValues() const noexcept;
    // Puts a whole configuration on the knobs; the audio thread gets it at once.
    void applyValues(const feedarch::ParameterValues& values);

    bool randomize(feedarch::RandomScope scope, double intensity); // false while one is being made
    bool isRandomizing() const noexcept { return busy_; }
    void mutateOnce(double amount);
    bool canGo(int direction) const noexcept;
    void go(int direction); // -1 back, +1 forward through the sounds made so far

    bool sceneFilled(int scene) const;
    void storeScene(int scene);
    void clearScene(int scene);
    void editScene(int scene); // puts it on the knobs and switches the scenes off

    bool toggleRecording(); // false if the file could not be created
    juce::File recordingFile() const { return recording_; }
    feedarch::AudioEngine& engine() noexcept { return *engine_; }

    std::atomic<bool> saveSoundWithProject{false};
    std::function<void()> onRandomDone;

    // ---- for the host ----
    void prepareToPlay(double sampleRate, int blockSize) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& layout) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;
    using juce::AudioProcessor::processBlockBypassed;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "FEEDARCH"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return std::numeric_limits<double>::infinity(); }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "FEEDARCH"; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override;
    void setStateInformation(const void* data, int size) override;

private:
    void handleAsyncUpdate() override;
    void syncParameters() noexcept;
    void sendScenes();
    feedarch::ParameterValues audibleBase() const; // the knobs, or the scene that plays
    void addStep(const feedarch::ParameterValues& before, const feedarch::ParameterValues& after);

    std::unique_ptr<feedarch::AudioEngine> engine_ = std::make_unique<feedarch::AudioEngine>();
    std::vector<EngineParameter*> parameters_;
    feedarch::ParameterValues sent_ = feedarch::defaultValues(); // audio thread
    std::atomic<unsigned> bulk_{0};                              // odd while a configuration is being written
    juce::AudioBuffer<float> dryDelay_;                          // for bypass, as long as the latency
    int dryAt_ = 0;
    bool prepared_ = false;

    mutable std::mutex sceneLock_;
    feedarch::SceneManager scenes_;

    // A restored sound waits here until the host really starts: many hosts prepare more than once.
    std::vector<std::uint8_t> waitingSound_;
    std::atomic<bool> soundStarted_{false};

    std::unique_ptr<feedarch::Audition> audition_;     // worker thread
    std::unique_ptr<feedarch::RandomizeEngine> random_; // worker thread
    std::thread worker_;
    std::atomic<bool> busy_{false};
    feedarch::ParameterValues before_{}, made_{};
    std::vector<feedarch::ParameterValues> steps_;
    std::size_t step_ = 0;
    std::optional<feedarch::ParameterValues> mutated_;   // result of the last mutation
    feedarch::ParameterValues origin_{};               // what mutations are measured against
    juce::Random dice_;
    juce::File recording_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FeedarchProcessor)
};
