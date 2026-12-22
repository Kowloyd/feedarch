#pragma once
#include "feedarch/FeedbackLine.h"
#include "feedarch/MasterProcessor.h"
#include "feedarch/Parameters.h"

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
    // For the GUI's stability display; safe to read from any thread.
    // loopGain: upper bound of the network's loop gain, 1 = 100 %. Above 1 it can sustain itself.
    // governorGain: how far the governor is holding feedback back, 1 = not at all.
    float loopGain() const noexcept { return loopGain_.load(std::memory_order_relaxed); }
    float governorGain() const noexcept { return governorGain_.load(std::memory_order_relaxed); }

    int latencySamples() const noexcept { return limiter_.latency(); }

private:
    void readParameters(bool snap) noexcept;

    ParameterStore params_;
    std::array<FeedbackLine, kNumLines> lines_;
    FeedbackMatrix matrix_;
    std::atomic<float> loopGain_{0.0f}, governorGain_{1.0f};
    MasterProcessor master_;
    LookaheadLimiter limiter_;
    Smoother inputGain_, dryGain_, wetGain_, outputGain_;
    OnePole inputDcL_, inputDcR_;
    double inputDcK_ = 0.0;
    bool ready_ = false, snapNext_ = true;
};

} // namespace feedarch
