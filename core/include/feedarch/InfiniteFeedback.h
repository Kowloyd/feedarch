#pragma once
#include "feedarch/Dsp.h"

namespace feedarch {

// INFINITE: takes over what is in the loops and keeps it alive.
//
// While it is on, new input is shut out, every line feeds back at least a little, and the governor
// holds each group at the level it had when INFINITE was switched on, or higher if new input is let
// in. On release the level it
// holds sinks by 60 dB over the release time; louder new sound is left alone meanwhile, and after
// that the lines behave as the user has set them.
class InfiniteFeedback {
public:
    static constexpr double kLeastFeedback = 0.6;

    void prepare(double sampleRate) noexcept {
        sampleRate_ = sampleRate;
        level_.prepare(sampleRate, 0.05);
        input_.prepare(sampleRate, 0.05);
        reset();
    }
    void reset() noexcept {
        level_.snap(0.0);
        on_ = false;
        sunk_ = 1.0;
    }
    // inputAmount 0-1: how much new input still enters while INFINITE is on.
    void apply(bool on, double releaseSeconds, double inputAmount, bool snap) noexcept {
        if (on && !on_) ++activations_;
        on_ = on;
        if (on) sunk_ = 0.0;
        letsInputIn_ = inputAmount > 0.0;
        sinkStep_ = 1.0 / (releaseSeconds * sampleRate_);
        if (snap) {
            level_.snap(on ? 1.0 : 0.0);
            input_.snap(inputAmount);
        }
        level_.setTarget(on ? 1.0 : 0.0);
        input_.setTarget(inputAmount);
    }
    // Calculates the next n <= kChunk samples.
    void advance(int n) noexcept {
        for (int i = 0; i < n; ++i) {
            const double level = level_.next(), keep = input_.next();
            if (!on_ && sunk_ < 1.0) sunk_ = std::min(1.0, sunk_ + sinkStep_);
            gate_[i] = 1.0 - level * (1.0 - keep);
            holding_[i] = on_ ? level : 1.0 - sunk_;
            powerScale_[i] = sunk_ <= 0.0 ? 1.0 : (sunk_ >= 1.0 ? 0.0 : std::pow(10.0, -6.0 * sunk_));
        }
    }
    bool on() const noexcept { return on_; }
    unsigned activations() const noexcept { return activations_; }
    bool letsInputIn() const noexcept { return letsInputIn_; }
    double inputGate(int i) const noexcept { return gate_[i]; }
    double holding(int i) const noexcept { return holding_[i]; }       // 1 on, sinks to 0 on release
    double powerScale(int i) const noexcept { return powerScale_[i]; } // of the level to hold

private:
    double sampleRate_ = 48000.0, sunk_ = 1.0, sinkStep_ = 1.0;
    Smoother level_, input_;
    bool on_ = false, letsInputIn_ = false;
    unsigned activations_ = 0;
    double gate_[kChunk] = {}, holding_[kChunk] = {}, powerScale_[kChunk] = {};
};

} // namespace feedarch
