#pragma once
#include "feedarch/ControlEngine.h"
#include "feedarch/FeedbackLine.h"
#include "feedarch/MasterProcessor.h"
#include "feedarch/MemoryEngine.h"
#include "feedarch/Parameters.h"
#include "feedarch/SceneManager.h"
#include "feedarch/SoundCaptureEngine.h"

namespace feedarch {

// prepare() and reset() must not run at the same time as process().
class AudioEngine {
public:
    static constexpr double kOutputCeiling = 0.8912509381337456; // -1 dBFS

    // Allocates everything. Returns false for a sample rate outside 44.1-192 kHz.
    bool prepare(double sampleRate);

    // Silences the engine without allocating.
    void reset() noexcept;

    // Any buffer length. Accepts 0 (silence), 1 or 2 inputs and 1 or 2 outputs; input and output
    // may share memory. Real-time safe.
    void process(const float* const* in, int numIn, float* const* out, int numOut, int numSamples) noexcept;

    ParameterStore& parameters() noexcept { return params_; }

    // Which parameters may evolve and how the timeline runs. One non-audio thread at a time.
    void setControlProgram(const ControlProgram& p) { programs_.post(p); }

    // Scenes A to D, from SceneManager::bank(). One non-audio thread at a time.
    void setScenes(const SceneBank& b) { scenes_.post(b); }

    // Recording to a file; see SoundCaptureEngine.
    SoundCaptureEngine& capture() noexcept { return capture_; }

    // Song position and tempo. Call on the audio thread before process(). Movement restarts
    // whenever the host starts playing or jumps, so every playback and bounce runs the same.
    void setTransport(const Transport& t) noexcept { transport_ = t; }

    // The value that sounds now, after timeline, evolution and modulation. Any thread.
    float soundingValue(Param p) const noexcept { return sounding_[static_cast<std::size_t>(p)].load(std::memory_order_relaxed); }

    // For the GUI's stability display; safe to read from any thread.
    // loopGain: upper bound of the network's loop gain, 1 = 100 %. Above 1 it can sustain itself.
    // governorGain: how far the governor is holding feedback back, 1 = not at all.
    float loopGain() const noexcept { return loopGain_.load(std::memory_order_relaxed); }
    float governorGain() const noexcept { return governorGain_.load(std::memory_order_relaxed); }

    // The sound itself, for the user's "Save sound with project" choice: everything in the loops and
    // a held memory. Neither may run at the same time as process(). Call restoreSound() after
    // prepare() and after setting the parameters. Returns false, changing nothing, for bad data.
    std::vector<std::uint8_t> saveSound() const;
    bool restoreSound(const std::vector<std::uint8_t>& data);

    int latencySamples() const noexcept { return limiter_.latency(); }

private:
    void applyParameters(bool snap) noexcept;
    void applyLine(int line, bool snap) noexcept;
    void applyMatrix(bool snap) noexcept;
    void applyMaster(bool snap) noexcept;
    void applyChanges(const ParameterValues& before) noexcept;
    void followTransport(int numSamples) noexcept;
    void controlStep() noexcept;
    double value(Param p) const noexcept { return static_cast<double>(value_[static_cast<std::size_t>(p)]); }
    double value(int line, LineParam p) const noexcept { return value(lineParam(line, p)); }

    ParameterStore params_;
    ParameterValues base_ = defaultValues(), value_{}, previous_{}; // as set by the user, as it sounds, one step earlier
    std::array<std::atomic<float>, kNumParams> sounding_{};
    ControlEngine control_;
    Mailbox<ControlProgram> programs_;
    Mailbox<SceneBank> scenes_;
    ScenePlayer scenePlayer_;
    SoundCaptureEngine capture_;
    Transport transport_;
    bool moving_ = false, wasPlaying_ = false;
    double songPosition_ = 0.0;
    int untilStep_ = 0, refresh_ = 0;
    double inputPeak_ = 0.0, outputPeak_ = 0.0;
    bool keepSound_ = false; // a restored sound is waiting to be heard
    int quietFor_ = 0; // samples since the lines were last audible
    std::array<FeedbackLine, kNumLines> lines_;
    FeedbackMatrix matrix_;
    std::atomic<float> loopGain_{0.0f}, governorGain_{1.0f};
    InfiniteFeedback infinite_;
    MemoryEngine memory_;
    MasterProcessor master_;
    LookaheadLimiter limiter_;
    Smoother inputGain_, dryGain_, wetGain_, outputGain_;
    OnePole inputDcL_, inputDcR_;
    double inputDcK_ = 0.0, sampleRate_ = 48000.0;
    bool ready_ = false, snapNext_ = true;
};

} // namespace feedarch
